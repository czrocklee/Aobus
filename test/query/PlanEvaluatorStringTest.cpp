// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "test/query/ExecutionPlanTestSupport.h"
#include "test/query/PlanEvaluatorTestSupport.h"
#include <ao/library/DictionaryStore.h>
#include <ao/library/TrackView.h>
#include <ao/query/FieldIds.h>
#include <ao/query/PlanEvaluator.h>
#include <ao/query/detail/Bytecode.h>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string_view>

namespace ao::query::test
{
  TEST_CASE("PlanEvaluator - matches unquoted title LIKE substrings")
  {
    auto const expr = parseOk("$title ~ Test");
    auto const plan = compileOk(expr);
    auto const evaluator = PlanEvaluator{};

    auto const track1 = TestTrack{"Test Title"};
    auto result = evaluator.matchesFullPlan(plan, track1.view());
    CHECK(result == true);

    auto const track2 = TestTrack{"Another Title"};
    result = evaluator.matchesFullPlan(plan, track2.view());
    CHECK(result == false);
  }

  TEST_CASE("PlanEvaluator - matches Unicode caseless title substrings")
  {
    auto const plan = compileOk(parseOk(R"($title ~ "DVOŘÁK STRASSE")"));
    auto const evaluator = PlanEvaluator{};
    auto const track = TestTrack{"Dvořák Straße"};

    CHECK(evaluator.matchesFullPlan(plan, track.view()));
  }

  TEST_CASE("PlanEvaluator - applies full Unicode case folding")
  {
    auto const evaluator = PlanEvaluator{};
    auto const germanTrack = TestTrack{"Die Straße"};
    auto const greekTrack = TestTrack{"Οδυσσεύς"};

    CHECK(evaluator.matchesFullPlan(compileOk(parseOk(R"($title ~ "STRASSE")")), germanTrack.view()));
    CHECK(evaluator.matchesFullPlan(compileOk(parseOk(R"($title ~ "ΟΔΥΣΣΕΎΣ")")), greekTrack.view()));
  }

  TEST_CASE("PlanEvaluator - keeps URI substring matching byte-exact")
  {
    auto evaluator = PlanEvaluator{};
    auto track = TestTrack{TrackSpec{.uri = "Music/Cafe\u0301.flac"}};
    auto const matches = [&](std::string_view const text)
    {
      auto plan = ExecutionPlan{};
      plan.stringConstants.emplace_back(text);
      plan.instructions.push_back(
        {.op = OpCode::LoadField, .field = static_cast<std::uint8_t>(Field::Uri), .operand = 0});
      plan.instructions.push_back({.op = OpCode::LoadConstant, .operand = 1, .constValue = 0});
      plan.instructions.push_back({.op = OpCode::Like, .field = static_cast<std::uint8_t>(Field::Uri), .operand = 1});
      plan.accessProfile = AccessProfile::ColdOnly;
      return evaluator.matchesFullPlan(plan, track.coldOnlyView());
    };

    CHECK(matches("Cafe\u0301"));
    CHECK_FALSE(matches("Café"));
    CHECK_FALSE(matches("music/"));
  }

  TEST_CASE("PlanEvaluator - matches title equality case-sensitively")
  {
    auto const expr = parseOk("$title = 'Hello World'");
    auto const plan = compileOk(expr);
    auto const evaluator = PlanEvaluator{};

    auto const track1 = TestTrack{"Hello World"};
    auto result = evaluator.matchesFullPlan(plan, track1.view());
    CHECK(result == true);

    auto const track2 = TestTrack{"hello world"}; // case-sensitive
    result = evaluator.matchesFullPlan(plan, track2.view());
    CHECK(result == false);

    auto const track3 = TestTrack{"Hello"};
    result = evaluator.matchesFullPlan(plan, track3.view());
    CHECK(result == false);
  }

  TEST_CASE("PlanEvaluator - matches title inequality case-sensitively")
  {
    auto const expr = parseOk("$title != 'Hello'");
    auto const plan = compileOk(expr);
    auto const evaluator = PlanEvaluator{};

    auto const track1 = TestTrack{"Hello World"};
    auto result = evaluator.matchesFullPlan(plan, track1.view());
    CHECK(result == true);

    auto const track2 = TestTrack{"Hello"};
    result = evaluator.matchesFullPlan(plan, track2.view());
    CHECK(result == false);

    auto const track3 = TestTrack{"Goodbye"};
    result = evaluator.matchesFullPlan(plan, track3.view());
    CHECK(result == true);
  }

  TEST_CASE("PlanEvaluator - compares titles below a string bound")
  {
    auto const expr = parseOk("$title < 'zoo'");
    auto const plan = compileOk(expr);
    auto const evaluator = PlanEvaluator{};

    auto const track1 = TestTrack{"apple"};
    auto result = evaluator.matchesFullPlan(plan, track1.view());
    CHECK(result == true);

    auto const track2 = TestTrack{"zoo"};
    result = evaluator.matchesFullPlan(plan, track2.view());
    CHECK(result == false);

    auto const track3 = TestTrack{"zooExtra"};
    result = evaluator.matchesFullPlan(plan, track3.view());
    CHECK(result == false);
  }

  TEST_CASE("PlanEvaluator - compares titles above a string bound case-sensitively")
  {
    auto const expr = parseOk("$title > 'apple'");
    auto const plan = compileOk(expr);
    auto const evaluator = PlanEvaluator{};

    auto const track1 = TestTrack{"banana"};
    auto result = evaluator.matchesFullPlan(plan, track1.view());
    CHECK(result == true);

    auto const track2 = TestTrack{"apple"};
    result = evaluator.matchesFullPlan(plan, track2.view());
    CHECK(result == false);

    auto const track3 = TestTrack{"Apple"}; // case-sensitive
    result = evaluator.matchesFullPlan(plan, track3.view());
    CHECK(result == false);
  }

  TEST_CASE("PlanEvaluator - keeps digit-only quoted literals as text")
  {
    auto const evaluator = PlanEvaluator{};
    auto const track = TestTrack{"002020"};

    CHECK(evaluator.matchesFullPlan(compileOk(parseOk("$title = '002020'")), track.view()));
    CHECK(evaluator.matchesFullPlan(compileOk(parseOk("'002020' = $title")), track.view()));
    CHECK_FALSE(evaluator.matchesFullPlan(compileOk(parseOk("$title = '2020'")), track.view()));
  }

  TEST_CASE("PlanEvaluator - orders text literals lexicographically")
  {
    auto const evaluator = PlanEvaluator{};
    auto const track = library::TrackView{{}, {}};

    CHECK(evaluator.matchesFullPlan(compileOk(parseOk("'2' > '10'")), track));
    CHECK_FALSE(evaluator.matchesFullPlan(compileOk(parseOk("'2' < '10'")), track));
  }

  TEST_CASE("PlanEvaluator - compares scalar text fields across storage kinds")
  {
    auto track = TrackFixture{TrackSpec{
      .title = "Goldberg",
      .artist = "Goldberg",
      .album = "Aria",
      .customPairs = {{"label", "Goldberg"}, {"movement", "Aria"}},
    }};
    auto const evaluator = PlanEvaluator{};
    auto const matches = [&](std::string_view expression)
    {
      auto const plan = compileOk(parseOk(expression));
      return matchesFullPlanWithDictionary(evaluator, plan, track.view(), track.dictionary());
    };

    CHECK(matches("$title = $title"));
    CHECK_FALSE(matches("$title != $title"));
    CHECK(matches("$title = $artist"));
    CHECK(matches("$artist = %label"));
    CHECK(matches("%movement = $album"));
    CHECK(matches("%label > %movement"));
    CHECK(matches("%movement < $artist"));
    CHECK_FALSE(matches("$title = %movement"));
  }

  TEST_CASE("PlanEvaluator - distinguishes missing from empty text in field comparisons")
  {
    auto track = TrackFixture{TrackSpec{
      .title = "",
      .artist = "",
      .album = "future",
      .customPairs = {{"empty", ""}, {"nonempty", "value"}},
    }};
    auto const evaluator = PlanEvaluator{};
    auto const matches = [&](std::string_view expression)
    {
      auto const plan = compileOk(parseOk(expression));
      return matchesFullPlanWithDictionary(evaluator, plan, track.view(), track.dictionary());
    };

    CHECK_FALSE(matches("%missing = %empty"));
    CHECK_FALSE(matches("%empty = %missing"));
    CHECK(matches("%missing != %empty"));
    CHECK(matches("%empty != %missing"));
    CHECK_FALSE(matches("%missing <= $title"));
    CHECK_FALSE(matches("$title >= %missing"));

    // The album interns the key without giving this track a custom value for it.
    REQUIRE(track.dictionary().findId("future"));
    CHECK_FALSE(matches("%future = $title"));
    CHECK_FALSE(matches("$title = %future"));
    CHECK(matches("%future != $title"));
    CHECK(matches("$title != %future"));
    CHECK_FALSE(matches("%future <= $title"));
    CHECK_FALSE(matches("$title >= %future"));
    CHECK(matches("$title = %empty"));

    CHECK_FALSE(matches("$artist = $title"));
    CHECK(matches("$artist != $title"));
    CHECK(matches("$artist <= $title"));
    CHECK(matches("$artist >= $title"));
    CHECK(matches("$artist < %nonempty"));
    CHECK_FALSE(matches("%missing < %nonempty"));
  }

  TEST_CASE("PlanEvaluator - matches quoted title LIKE substrings")
  {
    auto const expr = parseOk(R"($title ~ "Bach")");
    auto const plan = compileOk(expr);
    auto const evaluator = PlanEvaluator{};

    auto const track1 = TestTrack{"Bach Greatest Hits"};
    auto result = evaluator.matchesFullPlan(plan, track1.view());
    CHECK(result == true);

    auto const track2 = TestTrack{"Mozart Symphony"};
    result = evaluator.matchesFullPlan(plan, track2.view());
    CHECK(result == false);

    auto const track3 = TestTrack{"Bach"};
    result = evaluator.matchesFullPlan(plan, track3.view());
    CHECK(result == true);
  }
} // namespace ao::query::test
