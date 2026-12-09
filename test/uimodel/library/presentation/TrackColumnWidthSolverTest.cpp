// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/uimodel/library/presentation/TrackColumnWidthSolver.h>

#include <ao/rt/TrackField.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <numeric>
#include <vector>

namespace ao::uimodel::test
{
  namespace
  {
    TrackColumnSolveSpec flexible(rt::TrackField field,
                                  double weight = 1.0,
                                  std::int32_t defaultWidth = 100,
                                  std::int32_t minimumWidth = 20)
    {
      return TrackColumnSolveSpec{
        .field = field,
        .weight = weight,
        .fixedWidth = -1,
        .defaultWidth = defaultWidth,
        .minimumWidth = minimumWidth,
      };
    }

    TrackColumnSolveSpec fixed(rt::TrackField field, std::int32_t defaultWidth, std::int32_t minimumWidth = 40)
    {
      return TrackColumnSolveSpec{
        .field = field,
        .weight = -1.0,
        .fixedWidth = -1,
        .defaultWidth = defaultWidth,
        .minimumWidth = minimumWidth,
      };
    }

    std::int32_t totalWidth(std::vector<std::int32_t> const& widths)
    {
      return std::accumulate(widths.begin(), widths.end(), std::int32_t{0});
    }
  } // namespace

  TEST_CASE("TrackColumnWidthSolver - empty input produces no widths")
  {
    CHECK(solveTrackColumnWidths({}, 120).empty());
  }

  TEST_CASE("TrackColumnWidthSolver - distributes flexible columns by weight")
  {
    auto const specs = std::vector{
      fixed(rt::TrackField::Duration, 80),
      flexible(rt::TrackField::Title, 3.0),
      flexible(rt::TrackField::Artist, 1.0),
    };

    auto const widths = solveTrackColumnWidths(specs, 480);

    REQUIRE(widths.size() == 3);
    CHECK(widths[0] == 80);
    CHECK(widths[1] == 300);
    CHECK(widths[2] == 100);
    CHECK(totalWidth(widths) == 480);
  }

  TEST_CASE("TrackColumnWidthSolver - normalizes finite weights without overflowing")
  {
    auto const maximumWeight = std::numeric_limits<double>::max();

    SECTION("Weight sum")
    {
      auto const specs = std::vector{
        flexible(rt::TrackField::Title, maximumWeight),
        flexible(rt::TrackField::Artist, maximumWeight),
      };

      auto const widths = solveTrackColumnWidths(specs, 300);

      REQUIRE(widths.size() == 2);
      CHECK(widths[0] == 150);
      CHECK(widths[1] == 150);
    }

    SECTION("Weighted allocation product")
    {
      auto const specs = std::vector{
        flexible(rt::TrackField::Title, maximumWeight),
        flexible(rt::TrackField::Artist),
      };

      auto const widths = solveTrackColumnWidths(specs, 300);

      REQUIRE(widths.size() == 2);
      CHECK(widths[0] == 280);
      CHECK(widths[1] == 20);
    }

    SECTION("Rounded product limit during redistribution")
    {
      constexpr std::int32_t kMaximumWidth = std::numeric_limits<std::int32_t>::max();
      auto const weight = maximumWeight / (kMaximumWidth - 1);
      auto const specs = std::vector{
        fixed(rt::TrackField::Duration, kMaximumWidth, 1),
        flexible(rt::TrackField::Title, weight),
        flexible(rt::TrackField::Artist, weight / 2.0),
      };

      auto const resized = resizeTrackColumnSpecs(specs, rt::TrackField::Duration, 1, 0);

      REQUIRE(resized.size() == specs.size());
      CHECK(resized[1].weight == 1.333);
      CHECK(resized[2].weight == 0.667);
    }
  }

  TEST_CASE("TrackColumnWidthSolver - aggregates extreme dimensions without signed overflow")
  {
    auto const maximumWidth = std::numeric_limits<std::int32_t>::max();

    SECTION("Fixed widths")
    {
      auto const specs = std::vector{
        fixed(rt::TrackField::Year, maximumWidth),
        fixed(rt::TrackField::Duration, maximumWidth),
        flexible(rt::TrackField::Title),
      };

      auto const widths = solveTrackColumnWidths(specs, 300);

      CHECK(widths == std::vector<std::int32_t>{maximumWidth, maximumWidth, 20});
      auto const resized = resizeTrackColumnSpecs(specs, rt::TrackField::Title, 100, 300);
      REQUIRE(resized.size() == specs.size());
      CHECK(resized[0].fixedWidth == maximumWidth);
      CHECK(resized[1].fixedWidth == maximumWidth);
      CHECK(canonicalTrackColumnState(resized[2]).weight == 1.0);
    }

    SECTION("Fixed totals constrain resizing between flexible columns")
    {
      auto const specs = std::vector{
        fixed(rt::TrackField::Year, maximumWidth),
        fixed(rt::TrackField::Duration, maximumWidth),
        flexible(rt::TrackField::Title),
        flexible(rt::TrackField::Artist, 3.0),
      };
      CHECK(solveTrackColumnWidths(specs, 300) == std::vector<std::int32_t>{maximumWidth, maximumWidth, 20, 20});

      auto const resized = resizeTrackColumnSpecs(specs, rt::TrackField::Title, 100, 300);
      REQUIRE(resized.size() == specs.size());
      CHECK(resized[0].fixedWidth == maximumWidth);
      CHECK(resized[1].fixedWidth == maximumWidth);
      CHECK(resized[2].weight == 1.0);
      CHECK(resized[3].weight == 1.0);
    }

    SECTION("Flexible minimums and canonical width totals")
    {
      auto const specs = std::vector{
        flexible(rt::TrackField::Title, 1.0, maximumWidth, maximumWidth),
        flexible(rt::TrackField::Artist, 1.0, maximumWidth, maximumWidth),
      };

      CHECK(solveTrackColumnWidths(specs, 300) == std::vector<std::int32_t>{maximumWidth, maximumWidth});
      auto const canonical = specsFromWidths(specs, std::vector<std::int32_t>{maximumWidth, maximumWidth});
      REQUIRE(canonical.size() == specs.size());
      CHECK(canonical[0].weight == 1.0);
      CHECK(canonical[1].weight == 1.0);
    }
  }

  TEST_CASE("TrackColumnWidthSolver - canonical weights stay inside the persisted finite-positive domain")
  {
    auto const maximum = canonicalTrackColumnState(flexible(rt::TrackField::Title, std::numeric_limits<double>::max()));
    auto const minimum =
      canonicalTrackColumnState(flexible(rt::TrackField::Title, std::numeric_limits<double>::denorm_min()));

    CHECK(std::isfinite(maximum.weight));
    CHECK(maximum.weight > 0.0);
    CHECK(std::isfinite(minimum.weight));
    CHECK(minimum.weight == 0.001);
  }

  TEST_CASE("TrackColumnWidthSolver - pins minimum columns and redistributes remaining width")
  {
    auto const specs = std::vector{
      fixed(rt::TrackField::Duration, 50),
      flexible(rt::TrackField::Title, 1.0, 100, 80),
      flexible(rt::TrackField::Artist, 1.0, 100, 80),
      flexible(rt::TrackField::Album, 10.0, 100, 20),
    };

    auto const widths = solveTrackColumnWidths(specs, 330);

    REQUIRE(widths.size() == 4);
    CHECK(widths[0] == 50);
    CHECK(widths[1] == 80);
    CHECK(widths[2] == 80);
    CHECK(widths[3] == 120);
    CHECK(totalWidth(widths) == 330);
  }

  TEST_CASE("TrackColumnWidthSolver - returns minimum flexible widths when the viewport overflows")
  {
    auto const specs = std::vector{
      fixed(rt::TrackField::Duration, 100),
      flexible(rt::TrackField::Title, 1.0, 100, 80),
      flexible(rt::TrackField::Artist, 1.0, 100, 80),
    };

    auto const widths = solveTrackColumnWidths(specs, 200);

    REQUIRE(widths.size() == 3);
    CHECK(widths[0] == 100);
    CHECK(widths[1] == 80);
    CHECK(widths[2] == 80);
    CHECK(totalWidth(widths) == 260);
  }

  TEST_CASE("TrackColumnWidthSolver - leaves space when every visible column is fixed")
  {
    auto const specs = std::vector{
      fixed(rt::TrackField::Duration, 80),
      fixed(rt::TrackField::Year, 60),
    };

    auto const widths = solveTrackColumnWidths(specs, 400);

    REQUIRE(widths.size() == 2);
    CHECK(widths[0] == 80);
    CHECK(widths[1] == 60);
    CHECK(totalWidth(widths) == 140);
  }

  TEST_CASE("TrackColumnWidthSolver - derives stable weights from solved widths")
  {
    auto const specs = std::vector{
      fixed(rt::TrackField::Duration, 80),
      flexible(rt::TrackField::Title, 3.0),
      flexible(rt::TrackField::Artist, 1.0),
    };
    auto const widths = solveTrackColumnWidths(specs, 480);

    auto const resizedSpecs = specsFromWidths(specs, widths);
    auto const secondWidths = solveTrackColumnWidths(resizedSpecs, 480);

    REQUIRE(resizedSpecs.size() == 3);
    CHECK(resizedSpecs[1].weight == 1.5);
    CHECK(resizedSpecs[2].weight == 0.5);
    CHECK(secondWidths == widths);
  }

  TEST_CASE("TrackColumnWidthSolver - round-trips coarse non-dividing widths by sum and convergence")
  {
    // A coarse viewport that does not divide evenly across the weights exposes the
    // limit of weight-based round-tripping: canonical weights are rounded, so
    // re-deriving them from solved widths is not guaranteed to reproduce every
    // width. The contract the frontends rely on is weaker but still stable: the
    // total is preserved on every pass, drift stays within one unit per column,
    // and a second round-trip reaches a fixed point.
    constexpr std::int32_t kViewport = 7;
    auto const specs = std::vector{
      flexible(rt::TrackField::Title, 1.0, 100, 1),
      flexible(rt::TrackField::Artist, 1.0, 100, 1),
      flexible(rt::TrackField::Album, 1.0, 100, 1),
    };

    auto const firstWidths = solveTrackColumnWidths(specs, kViewport);
    REQUIRE(firstWidths.size() == 3);
    CHECK(totalWidth(firstWidths) == kViewport);

    auto const secondSpecs = specsFromWidths(specs, firstWidths);
    auto const secondWidths = solveTrackColumnWidths(secondSpecs, kViewport);
    REQUIRE(secondWidths.size() == 3);
    CHECK(totalWidth(secondWidths) == kViewport);

    for (std::size_t index = 0; index < firstWidths.size(); ++index)
    {
      CHECK(std::abs(secondWidths[index] - firstWidths[index]) <= 1);
    }

    auto const thirdSpecs = specsFromWidths(secondSpecs, secondWidths);
    auto const thirdWidths = solveTrackColumnWidths(thirdSpecs, kViewport);
    CHECK(thirdWidths == secondWidths);
  }

  TEST_CASE("TrackColumnWidthSolver - a committed flexible resize reprojects to the requested width")
  {
    // A resize is persisted as weights and solved again on the next frame.
    // Leftover units must follow the fractional parts, not column order, or
    // a column whose share is whole picks up a unit it was never given.
    auto const specs = std::vector{
      fixed(rt::TrackField::Duration, 8, 8),
      flexible(rt::TrackField::Title, 3.0, 24, 8),
      flexible(rt::TrackField::Artist, 1.0, 14, 8),
      flexible(rt::TrackField::Album, 1.0, 18, 8),
    };

    for (std::int32_t viewport = 40; viewport <= 240; ++viewport)
    {
      for (std::int32_t target = 8; target <= viewport - 8 - 16; ++target)
      {
        auto const widths =
          solveTrackColumnWidths(resizeTrackColumnSpecs(specs, rt::TrackField::Title, target, viewport), viewport);

        REQUIRE(widths.size() == 4);
        CAPTURE(viewport, target, widths);
        REQUIRE(widths[1] == target);
      }
    }
  }

  TEST_CASE("TrackColumnWidthSolver - resizes a flexible column by absorbing width on the right")
  {
    auto const specs = std::vector{
      flexible(rt::TrackField::Title),
      flexible(rt::TrackField::Artist),
      flexible(rt::TrackField::Album),
    };

    auto const resized = resizeTrackColumnSpecs(specs, rt::TrackField::Title, 300, 600);
    auto const widths = solveTrackColumnWidths(resized, 600);

    REQUIRE(widths.size() == 3);
    CHECK(widths[0] == 300);
    CHECK(widths[1] == 150);
    CHECK(widths[2] == 150);
    CHECK(totalWidth(widths) == 600);
  }

  TEST_CASE("TrackColumnWidthSolver - moves to left flexible columns only after right columns hit minimum")
  {
    auto const specs = std::vector{
      flexible(rt::TrackField::Artist, 1.0, 100, 80),
      flexible(rt::TrackField::Title, 1.0, 100, 80),
      flexible(rt::TrackField::Album, 1.0, 100, 180),
    };

    auto const resized = resizeTrackColumnSpecs(specs, rt::TrackField::Title, 300, 600);
    auto const widths = solveTrackColumnWidths(resized, 600);

    REQUIRE(widths.size() == 3);
    CHECK(widths[0] == 120);
    CHECK(widths[1] == 300);
    CHECK(widths[2] == 180);
    CHECK(totalWidth(widths) == 600);
  }

  TEST_CASE("TrackColumnWidthSolver - growing a column takes width from right donors that still have capacity")
  {
    // A one-unit reduction must skip the higher-weight donor already at its
    // minimum, rather than abandon the resize or spend width on the left.
    constexpr std::int32_t kTargetWidth = 96;
    auto specs = std::vector<TrackColumnSolveSpec>{};
    std::int32_t viewportWidth = 0;
    auto startWidths = std::vector<std::int32_t>{};
    auto expectedWidths = std::vector<std::int32_t>{};

    SECTION("No left donor keeps the unit with the right donor that has capacity")
    {
      specs = std::vector{
        flexible(rt::TrackField::Title, 1.0, 100, 20),
        flexible(rt::TrackField::Artist, 1.0, 100, 20),
        flexible(rt::TrackField::Album, 2.0, 100, 210),
      };
      viewportWidth = 400;
      startWidths = {95, 95, 210};
      expectedWidths = {96, 94, 210};
    }

    SECTION("An available left donor stays untouched while a right donor can shrink")
    {
      specs = std::vector{
        flexible(rt::TrackField::Genre, 1.0, 100, 20),
        flexible(rt::TrackField::Title, 1.0, 100, 20),
        flexible(rt::TrackField::Artist, 1.0, 100, 20),
        flexible(rt::TrackField::Album, 2.0, 100, 210),
      };
      viewportWidth = 495;
      startWidths = {95, 95, 95, 210};
      expectedWidths = {95, 96, 94, 210};
    }

    CHECK(solveTrackColumnWidths(specs, viewportWidth) == startWidths);

    auto const widths = solveTrackColumnWidths(
      resizeTrackColumnSpecs(specs, rt::TrackField::Title, kTargetWidth, viewportWidth), viewportWidth);

    REQUIRE(widths.size() == expectedWidths.size());
    CHECK(widths == expectedWidths);
    CHECK(totalWidth(widths) == viewportWidth);
  }

  TEST_CASE("TrackColumnWidthSolver - lets fixed resizing create overflow instead of rebounding")
  {
    auto const specs = std::vector{
      fixed(rt::TrackField::Duration, 80, 40),
      flexible(rt::TrackField::Title, 1.0, 100, 80),
    };

    auto const resized = resizeTrackColumnSpecs(specs, rt::TrackField::Duration, 560, 600);
    auto const widths = solveTrackColumnWidths(resized, 600);

    REQUIRE(widths.size() == 2);
    CHECK(widths[0] == 560);
    CHECK(widths[1] == 80);
    CHECK(totalWidth(widths) == 640);
  }

  TEST_CASE("TrackColumnWidthSolver - fixed overrides do not absorb another column's resize")
  {
    auto const specs = std::vector{
      TrackColumnSolveSpec{.field = rt::TrackField::Artist, .fixedWidth = 100},
      flexible(rt::TrackField::Album),
      flexible(rt::TrackField::Title),
      TrackColumnSolveSpec{.field = rt::TrackField::Genre, .fixedWidth = 100},
    };

    auto const grown = resizeTrackColumnSpecs(specs, rt::TrackField::Title, 140, 400);
    CHECK(solveTrackColumnWidths(grown, 400) == std::vector<std::int32_t>{100, 60, 140, 100});

    auto const shrunk = resizeTrackColumnSpecs(specs, rt::TrackField::Title, 60, 400);
    CHECK(solveTrackColumnWidths(shrunk, 400) == std::vector<std::int32_t>{100, 140, 60, 100});
  }

  TEST_CASE("TrackColumnWidthSolver - resizing a fixed override retains the fixed sizing role")
  {
    auto const specs = std::vector{
      TrackColumnSolveSpec{.field = rt::TrackField::Artist, .fixedWidth = 100},
      fixed(rt::TrackField::Duration, 80),
      flexible(rt::TrackField::Title, 1.0, 100, 80),
    };

    auto const overflow = resizeTrackColumnSpecs(specs, rt::TrackField::Artist, 250, 300);
    CHECK(solveTrackColumnWidths(overflow, 300) == std::vector<std::int32_t>{250, 80, 80});

    auto const minimum = resizeTrackColumnSpecs(specs, rt::TrackField::Artist, 0, 300);
    CHECK(solveTrackColumnWidths(minimum, 300) == std::vector<std::int32_t>{1, 80, 219});
  }

  TEST_CASE(
    "TrackColumnWidthSolver - a fixed column release is bounded by recipient capacity in an overflowing viewport")
  {
    constexpr std::int32_t kMaximumWidth = std::numeric_limits<std::int32_t>::max();
    constexpr std::int32_t kViewport = 300;
    auto specs = std::vector{
      flexible(rt::TrackField::Album, 1.0, 100, 80),
      fixed(rt::TrackField::Duration, kMaximumWidth, 1),
      TrackColumnSolveSpec{.field = rt::TrackField::Artist, .fixedWidth = 100},
      flexible(rt::TrackField::Title, 1.0, 100, 80),
    };

    SECTION("An ordinary release preserves weights even in an overflowing viewport")
    {
      specs[1].fixedWidth = 200;
      auto const resized = resizeTrackColumnSpecs(specs, rt::TrackField::Duration, 1, kViewport);

      REQUIRE(resized.size() == specs.size());
      // All 199 released units go to Title, even though only 39 fit the current viewport.
      CHECK(resized[0].weight == 0.446);
      CHECK(resized[3].weight == 1.554);
      CHECK(solveTrackColumnWidths(resized, kViewport) == std::vector<std::int32_t>{80, 1, 100, 119});
    }

    SECTION("A saturated recipient does not wrap to its minimum")
    {
      auto const resized = resizeTrackColumnSpecs(specs, rt::TrackField::Duration, 1, kViewport);

      REQUIRE(resized.size() == specs.size());
      CHECK(resized[0].weight == 0.001);
      CHECK(resized[3].weight == 2.0);
      CHECK(solveTrackColumnWidths(resized, kViewport) == std::vector<std::int32_t>{80, 1, 100, 119});
    }
  }

  TEST_CASE("TrackColumnWidthSolver - reapportions a saturated recipient's share on the right before layout")
  {
    constexpr std::int32_t kMaximumWidth = std::numeric_limits<std::int32_t>::max();
    constexpr std::int32_t kQuarterWidth = (kMaximumWidth / 4) + 1;
    auto const specs = std::vector{
      flexible(rt::TrackField::Genre, 1.0, kQuarterWidth),
      fixed(rt::TrackField::Duration, kMaximumWidth, 1),
      flexible(rt::TrackField::Album, 8.0, 3 * kQuarterWidth),
      flexible(rt::TrackField::Title, 1.0, kQuarterWidth),
      flexible(rt::TrackField::Artist, 2.0, kQuarterWidth),
    };

    auto const resized = resizeTrackColumnSpecs(specs, rt::TrackField::Duration, 1, 0);

    REQUIRE(resized.size() == specs.size());
    CHECK(resized[1].fixedWidth == 1);
    // Album fills to INT32_MAX; Title and Artist split the rest 1:2. Genre does not grow.
    CHECK(resized[0].weight == 0.4);
    CHECK(resized[2].weight == 1.6);
    CHECK(resized[3].weight == 0.8);
    CHECK(resized[4].weight == 1.2);
  }

  TEST_CASE("TrackColumnWidthSolver - grows left recipients when the right side has no capacity before layout")
  {
    constexpr std::int32_t kMaximumWidth = std::numeric_limits<std::int32_t>::max();
    auto const specs = std::vector{
      flexible(rt::TrackField::Album, 1.0, kMaximumWidth / 2),
      fixed(rt::TrackField::Duration, kMaximumWidth, 1),
      flexible(rt::TrackField::Title, 1.0, kMaximumWidth - (kMaximumWidth / 4)),
      TrackColumnSolveSpec{.field = rt::TrackField::Artist, .fixedWidth = 100},
    };

    auto const resized = resizeTrackColumnSpecs(specs, rt::TrackField::Duration, 1, 0);

    REQUIRE(resized.size() == specs.size());
    CHECK(resized[1].fixedWidth == 1);
    CHECK(resized[3].fixedWidth == 100);
    // Both recipients reach INT32_MAX; the excess that fits neither is not assigned to the override.
    CHECK(resized[0].weight == 1.0);
    CHECK(resized[2].weight == 1.0);
  }

  TEST_CASE("TrackColumnWidthSolver - clamps flexible resizing to the representable width")
  {
    auto const specs = std::vector{
      fixed(rt::TrackField::Duration, 100),
      flexible(rt::TrackField::Title, 1.0, 100, 100),
      flexible(rt::TrackField::Artist, 1.0, 100, 100),
    };

    auto const resized = resizeTrackColumnSpecs(specs, rt::TrackField::Title, 350, 400);
    auto const widths = solveTrackColumnWidths(resized, 400);

    REQUIRE(widths.size() == 3);
    CHECK(widths[0] == 100);
    CHECK(widths[1] == 200);
    CHECK(widths[2] == 100);
    CHECK(totalWidth(widths) == 400);
  }

  TEST_CASE("TrackColumnWidthSolver - builds pixel specs and canonical layout states")
  {
    auto const fields = std::vector{rt::TrackField::Title, rt::TrackField::Duration};
    auto const stored = std::vector{
      TrackColumnState{.field = rt::TrackField::Title, .width = 321, .weight = 2.34567},
      TrackColumnState{.field = rt::TrackField::Duration, .width = 95, .weight = 4.0},
    };

    auto const specs = pixelTrackColumnSpecs(fields, stored);

    REQUIRE(specs.size() == 2);
    CHECK(specs[0].field == rt::TrackField::Title);
    CHECK(specs[0].fixedWidth == -1);
    CHECK(specs[0].weight == 2.34567);
    CHECK(specs[1].field == rt::TrackField::Duration);
    CHECK(specs[1].fixedWidth == 95);
    CHECK(specs[1].weight == -1.0);

    auto const titleState = canonicalTrackColumnState(specs[0]);
    auto const durationState = canonicalTrackColumnState(specs[1]);

    CHECK(titleState.field == rt::TrackField::Title);
    CHECK(titleState.width == -1);
    CHECK(titleState.weight == 2.346);
    CHECK(durationState.field == rt::TrackField::Duration);
    CHECK(durationState.width == 95);
    CHECK(durationState.weight == -1.0);
  }

  TEST_CASE("TrackColumnWidthSolver - falls back to preferred widths before a viewport exists")
  {
    auto const specs = std::vector{
      fixed(rt::TrackField::Duration, 80),
      flexible(rt::TrackField::Title, 1.0, 120, 72),
    };

    auto const widths = solveTrackColumnWidths(specs, 0);

    REQUIRE(widths.size() == 2);
    CHECK(widths[0] == 80);
    CHECK(widths[1] == 120);
  }
} // namespace ao::uimodel::test
