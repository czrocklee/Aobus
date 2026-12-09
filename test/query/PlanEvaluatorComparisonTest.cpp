// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "test/query/ExecutionPlanTestSupport.h"
#include "test/query/PlanEvaluatorTestSupport.h"
#include <ao/query/PlanEvaluator.h>

#include <catch2/catch_test_macros.hpp>

namespace ao::query::test
{
  TEST_CASE("PlanEvaluator - matches year equality and rejects different years")
  {
    auto const expr = parseOk("$year = 2020");
    auto const plan = compileOk(expr);
    auto const evaluator = PlanEvaluator{};

    auto const track1 = TestTrack{"Test", "Artist", "Album", "path", 2020};
    auto result = evaluator.matchesFullPlan(plan, track1.view());
    CHECK(result == true);

    auto const track2 = TestTrack{"Test", "Artist", "Album", "path", 2019};
    result = evaluator.matchesFullPlan(plan, track2.view());
    CHECK(result == false);

    auto const track3 = TestTrack{"Test", "Artist", "Album", "path", 2021};
    result = evaluator.matchesFullPlan(plan, track3.view());
    CHECK(result == false);
  }

  TEST_CASE("PlanEvaluator - matches duration above an exclusive threshold")
  {
    auto const expr = parseOk("@duration > 179000");
    auto const plan = compileOk(expr);
    auto const evaluator = PlanEvaluator{};

    auto const track1 = TestTrack{"Test", "Artist", "Album", "path", 2020, 5, 180000};
    auto result = evaluator.matchesFullPlan(plan, track1.view());
    CHECK(result == true);

    auto const track2 = TestTrack{"Test", "Artist", "Album", "path", 2020, 5, 170000};
    result = evaluator.matchesFullPlan(plan, track2.view());
    CHECK(result == false);

    auto const track3 = TestTrack{"Test", "Artist", "Album", "path", 2020, 5, 179000};
    result = evaluator.matchesFullPlan(plan, track3.view());
    CHECK(result == false);
  }

  TEST_CASE("PlanEvaluator - matches year inequality only for different years")
  {
    auto const expr = parseOk("$year != 2020");
    auto const plan = compileOk(expr);
    auto const evaluator = PlanEvaluator{};

    auto const track1 = TestTrack{"Test", "Artist", "Album", "path", 2020, 5, 180000};
    auto result = evaluator.matchesFullPlan(plan, track1.view());
    CHECK(result == false);

    auto const track2 = TestTrack{"Test", "Artist", "Album", "path", 2021, 5, 180000};
    result = evaluator.matchesFullPlan(plan, track2.view());
    CHECK(result == true);

    auto const track3 = TestTrack{"Test", "Artist", "Album", "path", 2019, 5, 180000};
    result = evaluator.matchesFullPlan(plan, track3.view());
    CHECK(result == true);
  }

  TEST_CASE("PlanEvaluator - matches duration at an inclusive threshold")
  {
    auto const expr = parseOk("@duration >= 180000");
    auto const plan = compileOk(expr);
    auto const evaluator = PlanEvaluator{};

    auto const track1 = TestTrack{"Test", "Artist", "Album", "path", 2020, 5, 180000};
    auto result = evaluator.matchesFullPlan(plan, track1.view());
    CHECK(result == true);

    auto const track2 = TestTrack{"Test", "Artist", "Album", "path", 2020, 5, 179999};
    result = evaluator.matchesFullPlan(plan, track2.view());
    CHECK(result == false);

    auto const track3 = TestTrack{"Test", "Artist", "Album", "path", 2020, 5, 180001};
    result = evaluator.matchesFullPlan(plan, track3.view());
    CHECK(result == true);
  }

  TEST_CASE("PlanEvaluator - matches years below an exclusive threshold")
  {
    auto const expr = parseOk("$year < 2021");
    auto const plan = compileOk(expr);
    auto const evaluator = PlanEvaluator{};

    auto const track1 = TestTrack{"Test", "Artist", "Album", "path", 2020};
    auto result = evaluator.matchesFullPlan(plan, track1.view());
    CHECK(result == true);

    auto const track2 = TestTrack{"Test", "Artist", "Album", "path", 2021};
    result = evaluator.matchesFullPlan(plan, track2.view());
    CHECK(result == false);

    auto const track3 = TestTrack{"Test", "Artist", "Album", "path", 2022};
    result = evaluator.matchesFullPlan(plan, track3.view());
    CHECK(result == false);
  }

  TEST_CASE("PlanEvaluator - matches year greater-than only above threshold")
  {
    auto const expr = parseOk("$year > 2000");
    auto const plan = compileOk(expr);
    auto const evaluator = PlanEvaluator{};

    auto const track1 = TestTrack{"Title", "Artist", "Album", "path", 2021};
    auto result = evaluator.matchesFullPlan(plan, track1.view());
    CHECK(result == true);

    auto const track2 = TestTrack{"Title", "Artist", "Album", "path", 1990};
    result = evaluator.matchesFullPlan(plan, track2.view());
    CHECK(result == false);

    auto const track3 = TestTrack{"Title", "Artist", "Album", "path", 2000};
    result = evaluator.matchesFullPlan(plan, track3.view());
    CHECK(result == false);
  }
} // namespace ao::query::test
