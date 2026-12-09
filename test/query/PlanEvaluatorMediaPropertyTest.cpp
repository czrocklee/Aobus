// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "test/query/ExecutionPlanTestSupport.h"
#include "test/query/PlanEvaluatorTestSupport.h"
#include <ao/AudioCodec.h>
#include <ao/query/PlanEvaluator.h>

#include <catch2/catch_test_macros.hpp>

#include <chrono>

namespace ao::query::test
{
  TEST_CASE("PlanEvaluator - matches bitrate comparisons")
  {
    auto const expr = parseOk("@bitrate >= 320000");
    auto const plan = compileOk(expr);
    auto const evaluator = PlanEvaluator{};

    auto const track1 = TestTrack{"Test", "Artist", "Album", "path", 2020, 5, 180000, 320000};
    auto result = evaluator.matchesFullPlan(plan, track1.view());
    CHECK(result == true);

    auto const track2 = TestTrack{"Test", "Artist", "Album", "path", 2020, 5, 180000, 256000};
    result = evaluator.matchesFullPlan(plan, track2.view());
    CHECK(result == false);

    auto const track3 = TestTrack{"Test", "Artist", "Album", "path", 2020, 5, 180000, 384000};
    result = evaluator.matchesFullPlan(plan, track3.view());
    CHECK(result == true);
  }

  TEST_CASE("PlanEvaluator - matches sample-rate comparisons")
  {
    auto const expr = parseOk("@sampleRate >= 48000");
    auto const plan = compileOk(expr);
    auto const evaluator = PlanEvaluator{};

    auto const track1 = TestTrack{"Test", "Artist", "Album", "path", 2020, 5, 180000, 320000, 48000};
    auto result = evaluator.matchesFullPlan(plan, track1.view());
    CHECK(result == true);

    auto const track2 = TestTrack{"Test", "Artist", "Album", "path", 2020, 5, 180000, 320000, 44100};
    result = evaluator.matchesFullPlan(plan, track2.view());
    CHECK(result == false);

    auto const track3 = TestTrack{"Test", "Artist", "Album", "path", 2020, 5, 180000, 320000, 96000};
    result = evaluator.matchesFullPlan(plan, track3.view());
    CHECK(result == true);
  }

  TEST_CASE("PlanEvaluator - evaluates duration bitrate and sample-rate unit constants")
  {
    auto const expr = parseOk("@duration >= 3m && @bitrate >= 256k && @sampleRate >= 44.1k");
    auto const plan = compileOk(expr);
    auto const evaluator = PlanEvaluator{};

    auto const track1 = TestTrack{"Test", "Artist", "Album", "path", 2020, 5, 180000, 320000, 44100};
    auto result = evaluator.matchesFullPlan(plan, track1.view());
    CHECK(result == true);

    auto const track2 = TestTrack{"Test", "Artist", "Album", "path", 2020, 5, 180000, 192000, 44100};
    result = evaluator.matchesFullPlan(plan, track2.view());
    CHECK(result == false);

    auto const track3 = TestTrack{"Test", "Artist", "Album", "path", 2020, 5, 180000, 320000, 32000};
    result = evaluator.matchesFullPlan(plan, track3.view());
    CHECK(result == false);

    auto const track4 = TestTrack{"Test", "Artist", "Album", "path", 2020, 5, 179999, 320000, 44100};
    result = evaluator.matchesFullPlan(plan, track4.view());
    CHECK(result == false);
  }

  TEST_CASE("PlanEvaluator - scales duration and bitrate units before comparison")
  {
    auto const spec = TrackSpec{.duration = std::chrono::minutes{3} + std::chrono::seconds{5}, .bitrate = 320000};

    auto const track = TrackFixture{spec};
    auto const evaluator = PlanEvaluator{};

    CHECK(evaluator.matchesFullPlan(compileOk(parseOk("@duration > 3m")), track.view()) == true);
    CHECK(evaluator.matchesFullPlan(compileOk(parseOk("@duration > 4m")), track.view()) == false);
    CHECK(evaluator.matchesFullPlan(compileOk(parseOk("@duration > 3m5s")), track.view()) == false);

    auto const bitratePlan = compileOk(parseOk("@bitrate = 320k"));
    CHECK(evaluator.matchesFullPlan(bitratePlan, track.view()) == true);

    auto mismatchingBitrateSpec = spec;
    mismatchingBitrateSpec.bitrate = 256000;
    auto const mismatchingBitrateTrack = TrackFixture{mismatchingBitrateSpec};
    CHECK(evaluator.matchesFullPlan(bitratePlan, mismatchingBitrateTrack.view()) == false);
  }

  TEST_CASE("PlanEvaluator - matches AAC codec expressions")
  {
    auto spec = TrackSpec{};
    spec.codec = AudioCodec::Aac;
    auto const track = TestTrack{spec};

    auto const evaluator = PlanEvaluator{};
    auto const plan = compileOk(parseOk("@codec = AAC"));

    CHECK(evaluator.matchesFullPlan(plan, track.view()) == true);

    auto nonAacSpec = TrackSpec{};
    nonAacSpec.codec = AudioCodec::Flac;
    auto const nonAacTrack = TestTrack{nonAacSpec};
    CHECK(evaluator.matchesFullPlan(plan, nonAacTrack.view()) == false);
  }
} // namespace ao::query::test
