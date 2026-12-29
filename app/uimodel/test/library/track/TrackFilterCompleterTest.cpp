// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "async/testing/ExecutorTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "uimodel/library/track/TrackFilterPolicy.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Runtime.h>
#include <ao/i18n/IcuCompletionAliases.h>
#include <ao/library/Credits.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/TrackStore.h>
#include <ao/query/Expression.h>
#include <ao/query/Parser.h>
#include <ao/query/PlanEvaluator.h>
#include <ao/query/QueryCompilation.h>
#include <ao/query/Serializer.h>
#include <ao/rt/TrackMutation.h>
#include <ao/rt/completion/CompletionAliasPolicy.h>
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionResult.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/uimodel/library/track/TrackFilter.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::uimodel::test
{
  namespace
  {
    std::vector<std::string> displayTexts(rt::CompletionResult const& result)
    {
      auto values = std::vector<std::string>{};
      values.reserve(result.items.size());

      for (auto const& item : result.items)
      {
        values.push_back(item.displayText);
      }

      return values;
    }

    std::string applyFirst(std::string text, rt::CompletionResult const& result)
    {
      REQUIRE_FALSE(result.items.empty());
      text.replace(result.replaceBegin, result.replaceEnd - result.replaceBegin, result.items.front().insertText);
      return text;
    }

    std::vector<TrackId> matchingTrackIds(library::MusicLibrary const& storage, std::string_view expression)
    {
      auto const expressionRes = query::parse(expression);
      REQUIRE(expressionRes);
      auto const planRes = query::compileQuery(*expressionRes);
      REQUIRE(planRes);
      auto const dictionary = library::DictionaryReadContext{storage.dictionary()};
      auto const binding = query::PlanBinding{*planRes, dictionary};
      auto const evaluator = query::PlanEvaluator{};
      auto const transaction = storage.readTransaction();
      auto const reader = storage.tracks().reader(transaction);
      auto ids = std::vector<TrackId>{};

      for (auto const& [id, track] : reader)
      {
        if (evaluator.matches(binding, track))
        {
          ids.push_back(id);
        }
      }

      return ids;
    }
  } // namespace

  TEST_CASE("TrackFilterCompleter - completes every live Quick-filter value kind")
  {
    auto libraryFixture = rt::test::MusicLibraryFixture{};
    auto const trackId =
      library::test::addTrackWithUniqueFixtureUri(libraryFixture.library(),
                                                  library::test::TrackSpec{
                                                    .title = "Title Match",
                                                    .artist = "Artist Match",
                                                    .album = "Album Match",
                                                    .albumArtist = "Album Artist Match",
                                                    .genre = "Genre Match",
                                                    .composer = "Composer Match",
                                                    .work = "Work Match",
                                                    .movement = "Movement Match",
                                                    .credits =
                                                      {
                                                        {"Conductor Match", library::CreditKind::Conductor, ""},
                                                        {"Ensemble Match", library::CreditKind::Ensemble, ""},
                                                        {"Soloist Match", library::CreditKind::Soloist, ""},
                                                      },
                                                    .tags = {"Tag Match"},
                                                  });
    auto changes = rt::test::makeStateOnlyLibraryChanges(libraryFixture.library());
    auto vocabulary = rt::CompletionService{libraryFixture.library(), changes};
    auto completer = TrackFilterCompleter{vocabulary};

    for (auto const& [prefix, expected] : std::vector<std::pair<std::string_view, std::vector<std::string>>>{
           {"Title", {"Title Match"}},
           {"Artist", {"Artist Match", "Album Artist Match"}},
           {"\"Album M", {"Album Match"}},
           {"\"Album A", {"Album Artist Match"}},
           {"Genre", {"Genre Match"}},
           {"Composer", {"Composer Match"}},
           {"Work", {"Work Match"}},
           {"Tag", {"Tag Match"}},
         })
    {
      CAPTURE(prefix);
      auto const optResult = completer.complete(prefix, prefix.size());

      REQUIRE(optResult);
      CHECK(optResult->replaceBegin == 0);
      CHECK(optResult->replaceEnd == prefix.size());
      REQUIRE(displayTexts(*optResult) == expected);

      for (std::size_t index = 0; index < expected.size(); ++index)
      {
        auto const& item = optResult->items[index];
        CHECK(item.insertText == "\"" + expected[index] + "\"");
        CHECK(item.detail.kind == rt::CompletionDetailKind::Frequency);
        CHECK(item.detail.frequency == 1);
        CHECK(item.detail.resolvedText.empty());
        CHECK(item.rank == static_cast<std::uint32_t>(index));
      }
    }

    for (auto const prefix : std::array<std::string_view, 4>{"Conductor", "Ensemble", "Movement", "Soloist"})
    {
      CAPTURE(prefix);
      CHECK_FALSE(completer.complete(prefix, prefix.size()));
    }

    REQUIRE_FALSE(completer.complete("Refreshed", 9));
    auto commands = rt::test::LibraryCommandsFixture{libraryFixture.library(), changes};
    auto const ids = std::array{trackId};
    auto const optOriginalTitle = completer.complete("\"Title M", 8);
    REQUIRE(optOriginalTitle);
    CHECK(displayTexts(*optOriginalTitle) == std::vector<std::string>{"Title Match"});
    REQUIRE(commands.updateMetadata(ids, rt::MetadataPatch{.optTitle = "Refreshed Title"}));
    CHECK_FALSE(completer.complete("\"Title M", 8));
    auto optRefreshed = completer.complete("Refreshed", 9);
    REQUIRE(optRefreshed);
    CHECK(displayTexts(*optRefreshed) == std::vector<std::string>{"Refreshed Title"});

    auto const optOriginalTag = completer.complete("\"Tag M", 6);
    REQUIRE(optOriginalTag);
    CHECK(displayTexts(*optOriginalTag) == std::vector<std::string>{"Tag Match"});
    REQUIRE(commands.editTags(ids, std::array{std::string{"Refreshed Tag"}}, std::array{std::string{"Tag Match"}}));
    CHECK_FALSE(completer.complete("\"Tag M", 6));
    optRefreshed = completer.complete("Refreshed", 9);
    REQUIRE(optRefreshed);
    CHECK(displayTexts(*optRefreshed) == std::vector<std::string>{"Refreshed Tag", "Refreshed Title"});
  }

  TEST_CASE("TrackFilterCompleter - ranks aggregate matches by live frequency then value")
  {
    auto libraryFixture = rt::test::MusicLibraryFixture{};
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(),
      library::test::TrackSpec{.title = "Alpine", .artist = "Alpha", .album = "", .tags = {"Alpha"}});
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "Second", .artist = "Alpha", .album = ""});
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "Third", .album = "Albatross"});
    auto const changes = rt::test::makeStateOnlyLibraryChanges(libraryFixture.library());
    auto vocabulary = rt::CompletionService{libraryFixture.library(), changes};
    auto completer = TrackFilterCompleter{vocabulary};

    auto const optResult = completer.complete("Al", 2, 2);

    REQUIRE(optResult);
    REQUIRE(displayTexts(*optResult) == std::vector<std::string>{"Alpha", "Albatross"});
    CHECK(optResult->items[0].detail.kind == rt::CompletionDetailKind::Frequency);
    CHECK(optResult->items[0].detail.frequency == 3);
    CHECK(optResult->items[0].rank == 0);
    CHECK(optResult->items[1].detail.kind == rt::CompletionDetailKind::Frequency);
    CHECK(optResult->items[1].detail.frequency == 1);
    CHECK(optResult->items[1].rank == 1);
  }

  TEST_CASE("TrackFilterCompleter - prefers frequent values with a one-item result bound")
  {
    auto libraryFixture = rt::test::MusicLibraryFixture{};
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "Match Alpha", .album = ""});
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "Match Zulu", .album = ""});
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "Match Zulu", .album = ""});
    auto const changes = rt::test::makeStateOnlyLibraryChanges(libraryFixture.library());
    auto vocabulary = rt::CompletionService{libraryFixture.library(), changes};
    auto completer = TrackFilterCompleter{vocabulary};

    auto const optResult = completer.complete("Match", 5, 1);

    REQUIRE(optResult);
    CHECK(displayTexts(*optResult) == std::vector<std::string>{"Match Zulu"});
    CHECK(optResult->items.front().detail.frequency == 2);
  }

  TEST_CASE("TrackFilterCompleter - replaces only the current Quick-filter term")
  {
    auto libraryFixture = rt::test::MusicLibraryFixture{};
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "Track", .artist = "Alpha", .album = ""});
    auto const changes = rt::test::makeStateOnlyLibraryChanges(libraryFixture.library());
    auto vocabulary = rt::CompletionService{libraryFixture.library(), changes};
    auto completer = TrackFilterCompleter{vocabulary};
    auto const text = std::string{"road Alzz trip"};
    auto const optResult = completer.complete(text, std::string_view{"road Al"}.size());

    REQUIRE(optResult);
    CHECK(optResult->replaceBegin == 5);
    CHECK(optResult->replaceEnd == 9);
    CHECK(applyFirst(text, *optResult) == "road \"Alpha\" trip");
  }

  TEST_CASE("TrackFilterCompleter - staged Quick results replace the current term while expressions stay synchronous",
            "[concurrency]")
  {
    auto fixture = rt::test::MusicLibraryFixture{};
    fixture.addTrack(library::test::TrackSpec{.title = "Zhou Live", .artist = "周杰倫"});
    auto executor = rt::test::ManualExecutor{};
    auto const changes = rt::test::makeLibraryChanges(executor, fixture.library());
    auto runtime = async::Runtime{executor, 1};
    auto const policyPtr = i18n::createIcuCompletionAliasPolicy();
    auto vocabulary = rt::CompletionService{fixture.library(), changes, nullptr, policyPtr.get(), &runtime};
    vocabulary.enableQuickPreparation(i18n::createIcuCompletionAliasPolicy());
    auto completer = TrackFilterCompleter{vocabulary};
    auto const text = std::string{"road zhouzz trip"};
    auto const cursor = std::string_view{"road zhou"}.size();
    auto responses = std::vector<rt::CompletionResponse>{};
    auto const subscription = vocabulary.onQuickReady([&] { responses.push_back(completer.query(text, cursor)); });

    auto const pending = completer.query(text, cursor);
    CHECK(pending.status.isPending());
    CHECK_FALSE(pending.optResult);
    auto const expression = completer.query("$ar", 3);
    CHECK(expression.status.isDefinitive());
    REQUIRE(expression.optResult);
    CHECK(applyFirst("$ar", *expression.optResult) == "$artist");
    auto const optSynchronous = completer.complete(text, cursor);
    REQUIRE(optSynchronous);
    CHECK(displayTexts(*optSynchronous) == std::vector<std::string>{"Zhou Live", "周杰倫"});

    REQUIRE(executor.tryDrainUntil([&] { return responses.size() == 2; }));
    auto const& partial = responses.front();
    CHECK(partial.status.isPending());
    REQUIRE(partial.optResult);
    CHECK(displayTexts(*partial.optResult) == std::vector<std::string>{"Zhou Live"});
    CHECK(applyFirst(text, *partial.optResult) == "road \"Zhou Live\" trip");
    auto const& ready = responses.back();
    CHECK(ready.status.isDefinitive());
    REQUIRE(ready.optResult);
    CHECK(ready.optResult->replaceBegin == 5);
    CHECK(ready.optResult->replaceEnd == 11);
    CHECK(displayTexts(*ready.optResult) == displayTexts(*optSynchronous));
  }

  TEST_CASE("TrackFilterCompleter - decodes quoted prefixes and replaces the full term around escapes")
  {
    struct Case final
    {
      std::string_view text;
      std::size_t cursor;
      std::string_view prefix;
      std::size_t replaceBegin;
      std::size_t replaceEnd;
    };

    for (auto const& example : std::array{
           Case{R"(go "ab\"cd" end)", 7, "ab\\", 3, 11},    // Between the backslash and the escaped quote.
           Case{R"(go "ab\"cd" end)", 8, "ab\"", 3, 11},    // The escaped quote is part of the prefix.
           Case{R"(go "ab cd ef)", 9, "ab cd", 3, 12},      // Unmatched quote extends to the end.
           Case{R"(go "ab\qcd" end)", 6, "ab", 3, 11},      // Before an unknown escape.
           Case{R"(go "ab\qcd" end)", 8, R"(ab\q)", 3, 11}, // After an unknown escape.
           Case{"go \"ab\\", 7, "ab\\", 3, 7},              // Trailing escape.
           Case{"go DEL\x7FSong end", 7, "DEL\x7F", 3, 11},
         })
    {
      CAPTURE(example.text, example.cursor);
      auto const optToken = detail::analyzeQuickFilterCompletion(example.text, example.cursor);
      REQUIRE(optToken);
      CHECK(optToken->prefix == example.prefix);
      CHECK(optToken->replaceBegin == example.replaceBegin);
      CHECK(optToken->replaceEnd == example.replaceEnd);
    }
  }

  TEST_CASE("TrackFilterCompleter - completes word prefixes without fuzzy correction")
  {
    auto libraryFixture = rt::test::MusicLibraryFixture{};
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "One", .artist = "Trevor Pinnock"});
    auto const changes = rt::test::makeStateOnlyLibraryChanges(libraryFixture.library());
    auto vocabulary = rt::CompletionService{libraryFixture.library(), changes};
    auto completer = TrackFilterCompleter{vocabulary};
    auto const prefix = std::string{"pinnock"};
    auto const optResult = completer.complete(prefix, prefix.size());

    REQUIRE(optResult);
    CHECK(displayTexts(*optResult) == std::vector<std::string>{"Trevor Pinnock"});
    CHECK(applyFirst(prefix, *optResult) == query::serialize(query::ConstantExpression{"Trevor Pinnock"}));
    CHECK_FALSE(completer.complete("innock", std::string_view{"innock"}.size()));
    CHECK_FALSE(completer.complete("pinnok", std::string_view{"pinnok"}.size()));
  }

  TEST_CASE("TrackFilterCompleter - quotes inserted values for lossless Quick-filter resolution")
  {
    auto libraryFixture = rt::test::MusicLibraryFixture{};
    auto const value = std::string{R"(C:\Music "Live")"};
    library::test::addTrackWithUniqueFixtureUri(libraryFixture.library(), library::test::TrackSpec{.title = value});
    auto const changes = rt::test::makeStateOnlyLibraryChanges(libraryFixture.library());
    auto vocabulary = rt::CompletionService{libraryFixture.library(), changes};
    auto completer = TrackFilterCompleter{vocabulary};
    auto const optResult = completer.complete("C:", 2);

    REQUIRE(optResult);
    auto const completed = applyFirst("C:", *optResult);
    CHECK(completed == query::serialize(query::ConstantExpression{value}));

    auto const resolved = resolveTrackFilter(completed);
    CHECK(resolved.mode == TrackFilterMode::Quick);
    CHECK(resolved.expression.contains(query::serialize(query::ConstantExpression{value})));
    CHECK(query::parse(resolved.expression).has_value());
  }

  TEST_CASE("TrackFilterCompleter - accepting a control character or literal escape matches only its track")
  {
    auto libraryFixture = rt::test::MusicLibraryFixture{};

    struct Selection final
    {
      std::string_view prefix;
      std::string_view title;
      TrackId id;
    };

    auto const add = [&](std::string_view prefix, std::string_view title)
    { return Selection{prefix, title, libraryFixture.addTrack(title)}; };
    auto const selections = std::array{
      add("Nul", std::string_view{"Nul\0Song", 8}),
      add("Nul", R"(Nul\x00Song)"),
      add("Page", "Page\fBreak"),
      add("Page", R"(Page\x0CBreak)"),
      add("DEL", "DEL\x7FSong"),
      add("DEL", R"(DEL\x7FSong)"),
      add("NEL", "NEL\u0085Song"),
      add("NEL", R"(NEL\x85Song)"),
      add("Line", "Line\nBreak"),
    };
    auto const changes = rt::test::makeStateOnlyLibraryChanges(libraryFixture.library());
    auto vocabulary = rt::CompletionService{libraryFixture.library(), changes};
    auto completer = TrackFilterCompleter{vocabulary};

    for (auto const& [prefix, title, id] : selections)
    {
      CAPTURE(prefix, title);
      auto const optResult = completer.complete(prefix, prefix.size());
      REQUIRE(optResult);
      auto const selected = std::ranges::find(optResult->items, title, &rt::CompletionItem::displayText);
      REQUIRE(selected != optResult->items.end());

      auto completed = std::string{prefix};
      completed.replace(optResult->replaceBegin, optResult->replaceEnd - optResult->replaceBegin, selected->insertText);
      auto const resolved = resolveTrackFilter(completed);
      CHECK(resolved.mode == TrackFilterMode::Quick);
      CHECK(matchingTrackIds(libraryFixture.library(), resolved.expression) == std::vector{id});
    }
  }

  TEST_CASE("TrackFilterCompleter - decodes a quoted hex prefix only through the caret")
  {
    auto libraryFixture = rt::test::MusicLibraryFixture{};
    auto const nelTitle = std::string{"NEL\u0085Song"};
    auto const literalTitle = std::string{R"(NEL\x85Song)"};
    libraryFixture.addTrack(nelTitle);
    libraryFixture.addTrack(literalTitle);
    auto const changes = rt::test::makeStateOnlyLibraryChanges(libraryFixture.library());
    auto vocabulary = rt::CompletionService{libraryFixture.library(), changes};
    auto completer = TrackFilterCompleter{vocabulary};
    auto const text = std::string{R"(déjà "NEL\x85junk" coda)"};
    auto const caret = std::string_view{R"(déjà "NEL\x85)"}.size();

    auto const optResult = completer.complete(text, caret);
    REQUIRE(optResult);
    CHECK(displayTexts(*optResult) == std::vector{nelTitle});
    CHECK(optResult->replaceBegin == std::string_view{"déjà "}.size());
    CHECK(optResult->replaceEnd == std::string_view{R"(déjà "NEL\x85junk")"}.size());
    CHECK(applyFirst(text, *optResult) == R"(déjà "NEL\x85Song" coda)");

    auto const optTruncated = completer.complete(text, caret - 1);
    REQUIRE(optTruncated);
    CHECK(displayTexts(*optTruncated) == std::vector{literalTitle});
  }

  TEST_CASE("TrackFilterCompleter - uses the explicit expression boundary shared with the resolver")
  {
    auto libraryFixture = rt::test::MusicLibraryFixture{};
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "P!nk Live", .artist = "P!nk"});
    auto const changes = rt::test::makeStateOnlyLibraryChanges(libraryFixture.library());
    auto vocabulary = rt::CompletionService{libraryFixture.library(), changes};
    auto completer = TrackFilterCompleter{vocabulary};

    auto optResult = completer.complete("P!n", 3);
    REQUIRE(optResult);
    auto const values = displayTexts(*optResult);
    REQUIRE_FALSE(values.empty());
    CHECK(values.front() == "P!nk");
    CHECK(resolveTrackFilter("P!nk").mode == TrackFilterMode::Quick);

    optResult = completer.complete("$ar", 3);
    REQUIRE(optResult);
    REQUIRE_FALSE(optResult->items.empty());
    CHECK(optResult->items.front().insertText == "$artist");
    CHECK(resolveTrackFilter("$artist = \"P!nk\"").mode == TrackFilterMode::Expression);

    CHECK_FALSE(completer.complete("", 0));
    CHECK_FALSE(completer.complete("road ", 5));
  }

  TEST_CASE("TrackFilterCompleter - romanized completion remains an original-text selection aid")
  {
    auto libraryFixture = rt::test::MusicLibraryFixture{};
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "One", .artist = "周杰倫"});
    auto const changes = rt::test::makeStateOnlyLibraryChanges(libraryFixture.library());
    auto const aliasPolicyPtr = i18n::createIcuCompletionAliasPolicy();
    auto vocabulary = rt::CompletionService{libraryFixture.library(), changes, nullptr, aliasPolicyPtr.get()};
    auto completer = TrackFilterCompleter{vocabulary};
    auto const prefix = std::string{"zhoujielun"};
    auto const response = completer.query(prefix, prefix.size());
    auto const optResult = completer.complete(prefix, prefix.size());

    REQUIRE(optResult);
    CHECK(displayTexts(*optResult) == std::vector<std::string>{"周杰倫"});
    auto const completed = applyFirst(prefix, *optResult);
    CHECK(response.status.isDefinitive());
    REQUIRE(response.optResult);
    CHECK(displayTexts(*response.optResult) == displayTexts(*optResult));
    CHECK(applyFirst(prefix, *response.optResult) == completed);
    CHECK(completed == query::serialize(query::ConstantExpression{"周杰倫"}));
    CHECK(query::parse(resolveTrackFilter(completed).expression).has_value());

    auto const unresolved = resolveTrackFilter(prefix);
    CHECK(unresolved.mode == TrackFilterMode::Quick);
    CHECK_FALSE(unresolved.expression.contains("周杰倫"));
    CHECK_FALSE(completer.complete("周abc", std::string_view{"周abc"}.size()));
  }

  TEST_CASE("TrackFilterCompleter - a failed alias-only query ends with an error rather than a definitive miss",
            "[concurrency]")
  {
    class FailingAliasPolicy final : public rt::CompletionAliasPolicy
    {
    public:
      Result<> makeAliasesInto(std::vector<std::string>& /*output*/,
                               std::string_view /*admittedUtf8Text*/) const override
      {
        return makeFailure(Error::Code::InitFailed, "Transform unavailable");
      }
    };

    auto fixture = rt::test::MusicLibraryFixture{};
    fixture.addTrack(library::test::TrackSpec{.title = "周杰倫", .artist = "", .album = ""});
    auto executor = rt::test::ManualExecutor{};
    auto const changes = rt::test::makeLibraryChanges(executor, fixture.library());
    auto runtime = async::Runtime{executor, 1};
    auto const policyPtr = i18n::createIcuCompletionAliasPolicy();
    auto vocabulary = rt::CompletionService{fixture.library(), changes, nullptr, policyPtr.get(), &runtime};
    vocabulary.enableQuickPreparation(std::make_unique<FailingAliasPolicy>());
    auto completer = TrackFilterCompleter{vocabulary};
    auto const prefix = std::string_view{"zhoujielun"};
    auto response = rt::CompletionResponse{};
    auto const subscription = vocabulary.onQuickReady([&] { response = completer.query(prefix, prefix.size()); });

    response = completer.query(prefix, prefix.size());
    REQUIRE(response.status.isPending());
    REQUIRE(executor.tryDrainUntil([&] { return !response.status.isPending(); }));
    CHECK_FALSE(response.optResult);
    CHECK_FALSE(response.status.isDefinitive());
    CHECK(response.status.aliasError() == Error::Code::InitFailed);
  }

  TEST_CASE("TrackFilterCompleter - direct matches outrank aliases and alias collisions remain distinct")
  {
    auto libraryFixture = rt::test::MusicLibraryFixture{};
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "One", .artist = "周杰倫"});
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "Two", .artist = "周杰倫"});
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "Three", .artist = "Zhou Direct"});
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "Four", .artist = "王菲"});
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "Five", .artist = "王妃"});
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "Six", .artist = "宇多田ヒカル"});
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "Seven", .artist = "久石譲"});
    libraryFixture.addTrack("ハンバート ハンバート");
    auto const changes = rt::test::makeStateOnlyLibraryChanges(libraryFixture.library());
    auto const aliasPolicyPtr = i18n::createIcuCompletionAliasPolicy();
    auto vocabulary = rt::CompletionService{libraryFixture.library(), changes, nullptr, aliasPolicyPtr.get()};
    auto completer = TrackFilterCompleter{vocabulary};

    auto optResult = completer.complete("zhou", 4, 1);
    REQUIRE(optResult);
    CHECK(displayTexts(*optResult) == std::vector<std::string>{"Zhou Direct"});

    optResult = completer.complete("wangfei", 7);
    REQUIRE(optResult);
    CHECK(displayTexts(*optResult) == std::vector<std::string>{"王妃", "王菲"});

    optResult = completer.complete("hikaru", 6);
    REQUIRE(optResult);
    CHECK(displayTexts(*optResult) == std::vector<std::string>{"宇多田ヒカル"});

    optResult = completer.complete("hanbato", 7);
    REQUIRE(optResult);
    CHECK(displayTexts(*optResult) == std::vector<std::string>{"ハンバート ハンバート"});

    CHECK_FALSE(completer.complete("hisaishijoe", 11));
    optResult = completer.complete("jiushirang", 10);
    REQUIRE(optResult);
    CHECK(displayTexts(*optResult) == std::vector<std::string>{"久石譲"});
  }
} // namespace ao::uimodel::test
