// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "query/test/ExecutionPlanTestSupport.h"
#include "query/test/PlanEvaluatorTestSupport.h"
#include <ao/library/TrackView.h>
#include <ao/query/FieldIds.h>
#include <ao/query/PlanEvaluator.h>
#include <ao/query/detail/Bytecode.h>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <span>

namespace ao::query::test
{
  TEST_CASE("PlanEvaluator - rejects invalid string constant operands")
  {
    auto const evaluator = PlanEvaluator{};
    auto const track = TestTrack{"Title"};

    SECTION("OutOfRangeIndex")
    {
      auto plan = ExecutionPlan{};
      plan.stringConstants.emplace_back("Title");
      plan.instructions.push_back(
        {.op = OpCode::LoadField, .field = static_cast<std::uint8_t>(Field::Title), .operand = 0});
      plan.instructions.push_back({.op = OpCode::LoadConstant, .operand = 1, .constValue = 999});
      plan.instructions.push_back({.op = OpCode::Eq, .field = static_cast<std::uint8_t>(Field::Title), .operand = 1});

      CHECK_FALSE(evaluator.matchesFullPlan(plan, track.view()));
    }

    SECTION("NegativeIndex")
    {
      auto plan = ExecutionPlan{};
      plan.stringConstants.emplace_back("Title");
      plan.instructions.push_back(
        {.op = OpCode::LoadField, .field = static_cast<std::uint8_t>(Field::Title), .operand = 0});
      plan.instructions.push_back({.op = OpCode::LoadConstant, .operand = 1, .constValue = -1LL});
      plan.instructions.push_back({.op = OpCode::Eq, .field = static_cast<std::uint8_t>(Field::Title), .operand = 1});

      CHECK_FALSE(evaluator.matchesFullPlan(plan, track.view()));
    }

    SECTION("ValidIndex")
    {
      auto plan = ExecutionPlan{};
      plan.stringConstants.emplace_back("Title");
      plan.instructions.push_back(
        {.op = OpCode::LoadField, .field = static_cast<std::uint8_t>(Field::Title), .operand = 0});
      plan.instructions.push_back({.op = OpCode::LoadConstant, .operand = 1, .constValue = 0});
      plan.instructions.push_back({.op = OpCode::Eq, .field = static_cast<std::uint8_t>(Field::Title), .operand = 1});

      CHECK(evaluator.matchesFullPlan(plan, track.view()));
    }
  }

  TEST_CASE("PlanEvaluator - evaluates no-track-data plans without storage tiers")
  {
    auto const expr = parseOk("true");
    auto plan = compileOk(expr);
    auto const evaluator = PlanEvaluator{};

    auto const emptyView = library::TrackView{std::span<std::byte const>{}, std::span<std::byte const>{}};
    CHECK(plan.accessProfile == AccessProfile::NoTrackData);
    CHECK(evaluator.matches(plan, emptyView));

    // Exercise the compiled true instruction rather than the shortcut.
    plan.matchesAll = false;
    CHECK(evaluator.matchesFullPlan(plan, emptyView));

    auto const falsePlan = compileOk(parseOk("false"));
    CHECK(falsePlan.accessProfile == AccessProfile::NoTrackData);
    CHECK_FALSE(evaluator.matches(falsePlan, emptyView));
    CHECK_FALSE(evaluator.matchesFullPlan(falsePlan, emptyView));
  }

  TEST_CASE("PlanEvaluator - switching plan sizes and rows does not carry over an earlier match")
  {
    auto const longPlan = compileOk(parseOk("$year = 2020 && @duration >= 180000"));
    auto const shortPlan = compileOk(parseOk("$year = 2019"));
    auto empty = ExecutionPlan{};
    auto const current = TestTrack{TrackSpec{.year = 2020}};
    auto const previous = TestTrack{TrackSpec{.year = 2019}};
    auto const evaluator = PlanEvaluator{};

    CHECK(evaluator.matches(longPlan, current.view()));
    CHECK_FALSE(evaluator.matches(shortPlan, current.view()));
    CHECK_FALSE(evaluator.matches(longPlan, previous.view()));
    CHECK(evaluator.matches(shortPlan, previous.view()));
    CHECK_FALSE(evaluator.matchesFullPlan(empty, previous.view()));
    CHECK(evaluator.matches(longPlan, current.view()));
    CHECK_FALSE(evaluator.matches(empty, current.view()));

    empty.matchesAll = true;
    CHECK(evaluator.matchesFullPlan(empty, previous.view()));
  }

  TEST_CASE("PlanEvaluator - executes cold-only plans with cold-only track views")
  {
    auto const expr = parseOk("@duration >= 180000");
    auto const plan = compileOk(expr);
    auto const evaluator = PlanEvaluator{};

    CHECK(plan.accessProfile == AccessProfile::ColdOnly);

    auto const track = TestTrack{"Test", "Artist", "Album", "path", 2020, 5, 180000};
    CHECK(evaluator.matchesFullPlan(plan, track.coldOnlyView()) == true);
  }

  TEST_CASE("PlanEvaluator - executes mixed-access plans with both storage tiers")
  {
    auto const expr = parseOk("$year = 2020 && @duration >= 180000");
    auto const plan = compileOk(expr);
    auto const evaluator = PlanEvaluator{};

    CHECK(plan.accessProfile == AccessProfile::HotAndCold);

    auto const track = TestTrack{"Test", "Artist", "Album", "path", 2020, 5, 180000};
    CHECK(evaluator.matchesFullPlan(plan, track.view()));
  }
} // namespace ao::query::test
