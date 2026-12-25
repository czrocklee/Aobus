// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "library/testing/LibraryBinaryTestSupport.h"
#include "library/testing/PhysicalStoreTestSupport.h"
#include "query/test/ExecutionPlanTestSupport.h"
#include "query/test/PlanEvaluatorTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/CoreIds.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/TrackLayout.h>
#include <ao/library/TrackView.h>
#include <ao/library/WriteTransaction.h>
#include <ao/query/FieldIds.h>
#include <ao/query/PlanEvaluator.h>
#include <ao/query/detail/Bytecode.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ao::query::test
{
  TEST_CASE("PlanEvaluator - keeps OR candidates when only one branch requires a tag")
  {
    auto dictionaryFixture = DictionaryFixture{};
    auto const aimerId = dictionaryFixture.intern("Aimer");
    auto const& dictionary = dictionaryFixture.dictionary();

    auto const plan = compileOk(parseOk(R"($artist ~ "Aimer" or #Aimer)"));
    CHECK(plan.requiredTagSymbols.empty());

    auto const context = library::DictionaryReadContext{dictionary};
    auto const binding = PlanBinding{plan, context};
    auto const evaluator = PlanEvaluator{};

    auto artistMatchData = makeHotOnlyTrack(aimerId);
    auto const artistMatch = library::TrackView{artistMatchData, std::span<std::byte const>{}};
    CHECK(evaluator.matches(binding, artistMatch));

    auto const tagIds = std::array{aimerId};
    auto tagMatchData =
      makeHotOnlyTrack(kInvalidDictionaryId, kInvalidDictionaryId, kInvalidDictionaryId, kInvalidDictionaryId, tagIds);
    auto const tagMatch = library::TrackView{tagMatchData, std::span<std::byte const>{}};
    CHECK(evaluator.matches(binding, tagMatch));

    auto noMatchData = makeHotOnlyTrack();
    auto const noMatch = library::TrackView{noMatchData, std::span<std::byte const>{}};
    CHECK_FALSE(evaluator.matches(binding, noMatch));
  }

  TEST_CASE("PlanEvaluator - unresolved tag symbols are false and do not mutate the dictionary")
  {
    auto dictionaryFixture = DictionaryFixture{};
    auto const& dictionary = dictionaryFixture.dictionary();
    auto const plan = compileOk(parseOk("#future"));
    auto noTagsData = makeHotOnlyTrack();
    auto const noTags = library::TrackView{noTagsData, std::span<std::byte const>{}};

    CHECK_FALSE(matchesWithDictionary(PlanEvaluator{}, plan, noTags, dictionary));
    CHECK(dictionary.size() == 0);
    CHECK_FALSE(dictionary.findId("future"));
  }

  TEST_CASE("PlanEvaluator - matches present tags and rejects absent tags")
  {
    auto present = TrackFixture{TrackSpec{.tags = {"rock"}}};
    auto absent = TrackFixture{TrackSpec{.tags = {"jazz"}}};
    auto const plan = compileOk(parseOk("#rock"));
    auto const evaluator = PlanEvaluator{};

    CHECK(matchesWithDictionary(evaluator, plan, present.view(), present.dictionary()));
    CHECK_FALSE(matchesWithDictionary(evaluator, plan, absent.view(), absent.dictionary()));
  }

  TEST_CASE("PlanEvaluator - compares tag membership as a boolean even when the tag is missing")
  {
    auto present = TrackFixture{TrackSpec{.tags = {"rock"}}};
    auto absent = TrackFixture{TrackSpec{.artist = "rock"}};
    auto unresolved = TrackFixture{};
    auto const evaluator = PlanEvaluator{};
    auto const checkMatches = [&](std::string_view expression, bool matchesPresent, bool matchesMissing)
    {
      CAPTURE(expression);
      auto const plan = compileOk(parseOk(expression));
      CHECK(matchesWithDictionary(evaluator, plan, present.view(), present.dictionary()) == matchesPresent);
      CHECK(matchesWithDictionary(evaluator, plan, absent.view(), absent.dictionary()) == matchesMissing);
      CHECK(matchesWithDictionary(evaluator, plan, unresolved.view(), unresolved.dictionary()) == matchesMissing);
    };

    checkMatches("#rock = true", true, false);
    checkMatches("#rock != false", true, false);
    checkMatches("#rock = false", false, true);
    checkMatches("false = #rock", false, true);
    checkMatches("#rock != true", false, true);
    checkMatches("#rock > false", true, false);
    checkMatches("#rock < true", false, true);
    checkMatches("#rock in [false]", false, true);
    checkMatches("#rock? in [true, true]", true, false);
    checkMatches("#rock in [true, false]", true, true);
    checkMatches("#rock in false..false", false, true);
    checkMatches("#rock in true..true", true, false);
    checkMatches("#rock in false..true", true, true);
    checkMatches("#rock in true..false", false, false);
    checkMatches("(#rock = false) in [true]", false, true);
    checkMatches("#rock or (true in true..false)", true, false);
  }

  TEST_CASE("PlanEvaluator - matches numeric tag names and quoted custom keys")
  {
    auto spec = TrackSpec{};
    spec.tags.emplace_back("123");
    spec.customPairs.emplace_back("Replay Gain", "high");
    auto track = TrackFixture{spec};
    auto const plan = compileOk(parseOk(R"(#123 and %"Replay Gain" = "high")"));

    CHECK(matchesFullPlanWithDictionary(PlanEvaluator{}, plan, track.view(), track.dictionary()));
  }

  TEST_CASE("PlanEvaluator - matches empty and hex-escaped tag names and custom keys")
  {
    auto present = TrackFixture{TrackSpec{
      .tags = {"", std::string{"a\0b", 3}},
      .customPairs = {{"", "empty-key-value"}, {"Side\u008DB", "control-key-value"}},
    }};
    auto absent = TrackFixture{TrackSpec{
      .tags = {"rock", "a"},
      .customPairs = {{"catalog", "empty-key-value"}, {"SideB", "control-key-value"}},
    }};
    auto const evaluator = PlanEvaluator{};

    for (auto const* expression :
         {R"(#"")", R"(%"" = "empty-key-value")", R"(#["a\x00b"])", R"(%["Side\x8dB"] = "control-key-value")"})
    {
      CAPTURE(expression);
      auto const plan = compileOk(parseOk(expression));
      CHECK(matchesWithDictionary(evaluator, plan, present.view(), present.dictionary()));
      CHECK_FALSE(matchesWithDictionary(evaluator, plan, absent.view(), absent.dictionary()));
    }
  }

  TEST_CASE("PlanEvaluator - compiles tag fields into bindable field loads")
  {
    auto const plan = compileOk(parseOk("#tagname"));

    REQUIRE(plan.instructions.size() >= 3);
    CHECK(plan.instructions[0].op == OpCode::LoadField);
    CHECK(plan.instructions[0].field == static_cast<std::uint8_t>(Field::Tag));
    CHECK(plan.instructions.back().dictionarySymbol == 0);
    CHECK(plan.dictionarySymbols == std::vector<std::string>{"tagname"});
  }

  TEST_CASE("PlanEvaluator - reads track tag bloom bits from hot data")
  {
    {
      auto header = library::TrackHotHeader{};
      header.tagBloom = (1U << (10 & 31));
      auto data = serializeHeader(header);
      data.push_back(static_cast<std::byte>('\0'));
      auto const view = library::TrackView{data, std::span<std::byte const>{}};
      CHECK(view.tags().bloom() == (1U << 10));
    }

    {
      auto header = library::TrackHotHeader{};
      header.tagBloom = (1U << (32 & 31));
      auto data = serializeHeader(header);
      data.push_back(static_cast<std::byte>('\0'));
      auto const view = library::TrackView{data, std::span<std::byte const>{}};
      CHECK(view.tags().bloom() == 1U);
    }

    {
      auto header = library::TrackHotHeader{};
      header.tagBloom = (1U << (5 & 31)) | (1U << (20 & 31));
      auto data = serializeHeader(header);
      data.push_back(static_cast<std::byte>('\0'));
      auto const view = library::TrackView{data, std::span<std::byte const>{}};
      CHECK((view.tags().bloom() & (1U << 5)) != 0);
      CHECK((view.tags().bloom() & (1U << 20)) != 0);
    }
  }

  TEST_CASE("PlanEvaluator - verifies exact membership after a tag bloom collision")
  {
    auto dictionaryFixture = DictionaryFixture{};
    auto transaction = dictionaryFixture.writeTransaction();
    auto const targetId = ao::test::requireValue(physicalDictionary(transaction).intern("target"));

    for (std::int32_t index = 0; index < 31; ++index)
    {
      auto const filler = std::format("filler-{}", index);
      REQUIRE(physicalDictionary(transaction).intern(filler));
    }

    auto const collisionId = ao::test::requireValue(physicalDictionary(transaction).intern("collision"));
    REQUIRE(transaction.commit());
    REQUIRE(targetId != collisionId);
    REQUIRE((targetId.raw() & 31U) == (collisionId.raw() & 31U));

    auto const tagIds = std::array{collisionId};
    auto collisionData =
      makeHotOnlyTrack(kInvalidDictionaryId, kInvalidDictionaryId, kInvalidDictionaryId, kInvalidDictionaryId, tagIds);
    auto const collisionTrack = library::TrackView{collisionData, std::span<std::byte const>{}};
    auto const plan = compileOk(parseOk("#target"));

    CHECK_FALSE(matchesWithDictionary(PlanEvaluator{}, plan, collisionTrack, dictionaryFixture.dictionary()));
  }

  TEST_CASE("PlanEvaluator - tag bloom rejects before full bytecode evaluation")
  {
    auto dictionaryFixture = DictionaryFixture{};
    auto const requiredId = dictionaryFixture.intern("required");
    REQUIRE(requiredId != kInvalidDictionaryId);
    auto const plan = ExecutionPlan{
      .instructions = {{.op = OpCode::LoadConstant, .operand = 0, .constValue = 1}},
      .stringConstants = {},
      .recordingDateConstants = {},
      .inSets = {},
      .dictionarySymbols = {"required"},
      .requiredTagSymbols = {0},
      .matchesAll = false,
      .requiresDictionary = true,
      .accessProfile = AccessProfile::HotOnly,
    };
    auto const context = library::DictionaryReadContext{dictionaryFixture.dictionary()};
    auto const binding = PlanBinding{plan, context};
    auto data = makeHotOnlyTrack();
    auto const track = library::TrackView{data, std::span<std::byte const>{}};
    auto const evaluator = PlanEvaluator{};

    CHECK(evaluator.matchesFullPlan(binding, track));
    CHECK_FALSE(evaluator.matches(binding, track));
  }

  TEST_CASE("PlanEvaluator - requires every tag in an AND expression")
  {
    auto allTags = TrackFixture{TrackSpec{.tags = {"rock", "jazz", "blues"}}};
    auto rockOnly = TrackFixture{TrackSpec{.tags = {"rock"}}};
    auto const plan = compileOk(parseOk("#rock and #jazz"));
    auto const evaluator = PlanEvaluator{};

    CHECK(matchesWithDictionary(evaluator, plan, allTags.view(), allTags.dictionary()));
    CHECK_FALSE(matchesWithDictionary(evaluator, plan, rockOnly.view(), rockOnly.dictionary()));
  }

  TEST_CASE("PlanEvaluator - a new dictionary generation requires a new binding")
  {
    auto dictionaryFixture = DictionaryFixture{};
    auto const& dictionary = dictionaryFixture.dictionary();
    auto const plan = compileOk(parseOk("#future"));
    auto const oldContext = library::DictionaryReadContext{dictionary};
    auto const oldBinding = PlanBinding{plan, oldContext};

    auto transaction = dictionaryFixture.writeTransaction();
    auto const futureId = ao::test::requireValue(physicalDictionary(transaction).intern("future"));
    REQUIRE(transaction.commit());

    auto const tagIds = std::array{futureId};
    auto data =
      makeHotOnlyTrack(kInvalidDictionaryId, kInvalidDictionaryId, kInvalidDictionaryId, kInvalidDictionaryId, tagIds);
    auto const track = library::TrackView{data, std::span<std::byte const>{}};
    auto const evaluator = PlanEvaluator{};

    CHECK_FALSE(evaluator.matches(oldBinding, track));

    auto const newContext = library::DictionaryReadContext{dictionary};
    auto const newBinding = PlanBinding{plan, newContext};
    CHECK(evaluator.matches(newBinding, track));
  }
} // namespace ao::query::test
