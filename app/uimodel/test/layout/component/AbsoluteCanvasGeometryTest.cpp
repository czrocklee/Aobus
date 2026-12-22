// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/uimodel/layout/component/AbsoluteCanvasGeometry.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace ao::uimodel::test
{
  TEST_CASE("AbsoluteCanvasGeometry - orders items by z-index and insertion order")
  {
    auto items = std::vector<AbsoluteCanvasItem>{
      {.id = "middle", .rect = {.x = 10, .y = 20, .width = 80, .height = 40}, .zIndex = 2, .insertOrder = 1},
      {.id = "front", .rect = {.x = 10, .y = 20, .width = 80, .height = 40}, .zIndex = 5, .insertOrder = 0},
      {.id = "back", .rect = {.x = 10, .y = 20, .width = 80, .height = 40}, .zIndex = 2, .insertOrder = 0},
    };

    std::ranges::stable_sort(items,
                             [](AbsoluteCanvasItem const& itemA, AbsoluteCanvasItem const& itemB)
                             { return isAbsoluteCanvasBefore(itemA, itemB); });

    REQUIRE(items.size() == 3);
    CHECK(items[0].id == "back");
    CHECK(items[1].id == "middle");
    CHECK(items[2].id == "front");
  }

  TEST_CASE("AbsoluteCanvasGeometry - hit testing returns the topmost item")
  {
    SECTION("higher z-index wins and points outside every item miss")
    {
      auto const items = std::vector<AbsoluteCanvasItem>{
        {.id = "base", .rect = {.x = 10, .y = 20, .width = 100, .height = 70}, .zIndex = 2, .insertOrder = 4},
        {.id = "top", .rect = {.x = 30, .y = 40, .width = 40, .height = 30}, .zIndex = 7, .insertOrder = 1},
        {.id = "outside", .rect = {.x = 200, .y = 40, .width = 40, .height = 30}, .zIndex = 12, .insertOrder = 2},
      };

      auto const optHit = hitTestAbsoluteCanvas(items, 35, 45);

      REQUIRE(optHit);
      CHECK(items[*optHit].id == "top");
      CHECK(!hitTestAbsoluteCanvas(items, 180, 45).has_value());
    }

    SECTION("insertion order breaks equal z-index ties")
    {
      auto const items = std::vector<AbsoluteCanvasItem>{
        {.id = "first", .rect = {.x = 5, .y = 5, .width = 80, .height = 80}, .zIndex = 3, .insertOrder = 1},
        {.id = "second", .rect = {.x = 5, .y = 5, .width = 80, .height = 80}, .zIndex = 3, .insertOrder = 2},
      };

      auto const optHit = hitTestAbsoluteCanvas(items, 20, 20);

      REQUIRE(optHit);
      CHECK(items[*optHit].id == "second");
    }
  }

  TEST_CASE("AbsoluteCanvasGeometry - hit testing handles extents beyond coordinate limits")
  {
    constexpr auto kMin = std::numeric_limits<std::int32_t>::min();
    constexpr auto kMax = std::numeric_limits<std::int32_t>::max();

    SECTION("positive extents remain inclusive up to the coordinate limit")
    {
      auto const items = std::array{
        AbsoluteCanvasItem{.id = "wide", .rect = {.x = kMax - 4, .y = kMin, .width = 10, .height = 7}},
        AbsoluteCanvasItem{.id = "tall", .rect = {.x = kMin, .y = kMax - 4, .width = 7, .height = 10}},
      };

      CHECK(hitTestAbsoluteCanvas(items, kMax, kMin + 7) == std::size_t{0});
      CHECK(hitTestAbsoluteCanvas(items, kMin + 7, kMax) == std::size_t{1});
      CHECK_FALSE(hitTestAbsoluteCanvas(items, kMax, kMin + 8));
      CHECK_FALSE(hitTestAbsoluteCanvas(items, kMin + 8, kMax));
    }

    SECTION("negative extents do not wrap into a hit")
    {
      auto const items = std::array{
        AbsoluteCanvasItem{.id = "negative-width", .rect = {.x = kMin, .y = 0, .width = -1, .height = 7}},
        AbsoluteCanvasItem{.id = "negative-height", .rect = {.x = 0, .y = kMin, .width = 7, .height = -1}},
      };

      CHECK_FALSE(hitTestAbsoluteCanvas(items, kMin, 0));
      CHECK_FALSE(hitTestAbsoluteCanvas(items, 0, kMin));
    }
  }

  TEST_CASE("AbsoluteCanvasGeometry - detects resize corners with a small hit target")
  {
    CHECK(detectAbsoluteCanvasResizeCorner(120, 80, 4.0, 5.0) == AbsoluteCanvasResizeCorner::TopLeft);
    CHECK(detectAbsoluteCanvasResizeCorner(120, 80, 117.0, 6.0) == AbsoluteCanvasResizeCorner::TopRight);
    CHECK(detectAbsoluteCanvasResizeCorner(120, 80, 7.0, 76.0) == AbsoluteCanvasResizeCorner::BottomLeft);
    CHECK(detectAbsoluteCanvasResizeCorner(120, 80, 116.0, 79.0) == AbsoluteCanvasResizeCorner::BottomRight);
    CHECK(detectAbsoluteCanvasResizeCorner(120, 80, 45.0, 30.0) == AbsoluteCanvasResizeCorner::None);
  }

  TEST_CASE("AbsoluteCanvasGeometry - corner detection handles extreme and nonfinite positions")
  {
    constexpr auto kMax = std::numeric_limits<std::int32_t>::max();
    constexpr auto kEdge = static_cast<double>(kMax);
    constexpr auto kInfinity = std::numeric_limits<double>::infinity();
    constexpr auto kNaN = std::numeric_limits<double>::quiet_NaN();

    CHECK(detectAbsoluteCanvasResizeCorner(kMax, kMax, kEdge + 10.0, kEdge) == AbsoluteCanvasResizeCorner::BottomRight);
    CHECK(detectAbsoluteCanvasResizeCorner(kMax, kMax, kEdge + 11.0, kEdge) == AbsoluteCanvasResizeCorner::None);
    CHECK(detectAbsoluteCanvasResizeCorner(kMax, kMax, kNaN, kEdge) == AbsoluteCanvasResizeCorner::None);
    CHECK(detectAbsoluteCanvasResizeCorner(kMax, kMax, kEdge, kInfinity) == AbsoluteCanvasResizeCorner::None);
    CHECK(detectAbsoluteCanvasResizeCorner(kMax, kMax, -kInfinity, kEdge) == AbsoluteCanvasResizeCorner::None);
  }

  TEST_CASE("AbsoluteCanvasGeometry - snaps to the nearest grid line")
  {
    CHECK(snapAbsoluteCanvasValue(29, true, 8) == 32);
    CHECK(snapAbsoluteCanvasValue(27, true, 8) == 24);
    CHECK(snapAbsoluteCanvasValue(28, true, 8) == 32);
    CHECK(snapAbsoluteCanvasValue(-12, true, 8) == -8);
    CHECK(snapAbsoluteCanvasValue(-8, true, 8) == -8);
    CHECK(snapAbsoluteCanvasValue(-7, true, 8) == -8);
    CHECK(snapAbsoluteCanvasValue(-3, true, 8) == 0);
    CHECK(snapAbsoluteCanvasValue(29, false, 8) == 29);
    CHECK(snapAbsoluteCanvasValue(29, true, 0) == 29);
  }

  TEST_CASE("AbsoluteCanvasGeometry - snapping stays on representable grid lines at coordinate limits")
  {
    constexpr auto kMin = std::numeric_limits<std::int32_t>::min();
    constexpr auto kMax = std::numeric_limits<std::int32_t>::max();

    auto const upper = snapAbsoluteCanvasValue(kMax, true, 8);
    auto const lower = snapAbsoluteCanvasValue(kMin, true, 5);
    CHECK(upper == kMax - 7);
    CHECK(lower == kMin + 3);
    CHECK(snapAbsoluteCanvasValue(upper, true, 8) == upper);
    CHECK(snapAbsoluteCanvasValue(lower, true, 5) == lower);
  }

  TEST_CASE("AbsoluteCanvasGeometry - move drag stays raw until commit")
  {
    auto const start = AbsoluteCanvasRect{.x = 13, .y = 21, .width = 90, .height = 45};

    auto const live = updateAbsoluteCanvasMoveDrag(start, 14, 18);
    CHECK(live.x == 27);
    CHECK(live.y == 39);
    CHECK(live.width == 90);
    CHECK(live.height == 45);

    auto const committed = commitAbsoluteCanvasMoveDrag(start, 14, 18, true, 8);
    CHECK(committed.x == 24);
    CHECK(committed.y == 40);
    CHECK(committed.width == 90);
    CHECK(committed.height == 45);
  }

  TEST_CASE("AbsoluteCanvasGeometry - move drag saturates at coordinate limits")
  {
    constexpr auto kMin = std::numeric_limits<std::int32_t>::min();
    constexpr auto kMax = std::numeric_limits<std::int32_t>::max();
    auto const start = AbsoluteCanvasRect{.x = kMax - 1, .y = kMin + 1, .width = 90, .height = 45};

    SECTION("live movement does not wrap coordinates")
    {
      auto const live = updateAbsoluteCanvasMoveDrag(start, kMax, kMin);
      CHECK(live.x == kMax);
      CHECK(live.y == kMin);
      CHECK(live.width == 90);
      CHECK(live.height == 45);
    }

    SECTION("commit stays on the outermost representable grid lines")
    {
      auto const committed = commitAbsoluteCanvasMoveDrag(start, kMax, kMin, true, 1'500'000'000);
      CHECK(committed.x == 1'500'000'000);
      CHECK(committed.y == -1'500'000'000);
      CHECK(committed.width == 90);
      CHECK(committed.height == 45);
    }
  }

  TEST_CASE("AbsoluteCanvasGeometry - resize drag applies corner and minimum policy")
  {
    SECTION("top-left snaps origin and clamps dimensions to measured minimums")
    {
      auto const start = AbsoluteCanvasRect{.x = 50, .y = 70, .width = 120, .height = 90};

      auto const live =
        updateAbsoluteCanvasResizeDrag(start, AbsoluteCanvasResizeCorner::TopLeft, 98, 75, 64, 32, true, 8);

      CHECK(live.x == 152);
      CHECK(live.y == 144);
      CHECK(live.width == 64);
      CHECK(live.height == 32);
    }

    SECTION("top-right keeps the left edge fixed")
    {
      auto const start = AbsoluteCanvasRect{.x = 40, .y = 70, .width = 120, .height = 90};

      auto const live =
        updateAbsoluteCanvasResizeDrag(start, AbsoluteCanvasResizeCorner::TopRight, 17, 22, 60, 45, true, 8);

      CHECK(live.x == 40);
      CHECK(live.y == 96);
      CHECK(live.width == 137);
      CHECK(live.height == 68);
    }

    SECTION("bottom-left keeps the top edge fixed")
    {
      auto const start = AbsoluteCanvasRect{.x = 40, .y = 70, .width = 120, .height = 90};

      auto const live =
        updateAbsoluteCanvasResizeDrag(start, AbsoluteCanvasResizeCorner::BottomLeft, 18, 23, 60, 45, true, 8);

      CHECK(live.x == 56);
      CHECK(live.y == 70);
      CHECK(live.width == 102);
      CHECK(live.height == 113);
    }

    SECTION("bottom-right grows and commit snaps dimensions")
    {
      auto const start = AbsoluteCanvasRect{.x = 20, .y = 30, .width = 103, .height = 59};

      auto const live =
        updateAbsoluteCanvasResizeDrag(start, AbsoluteCanvasResizeCorner::BottomRight, 14, 9, 50, 30, true, 8);
      CHECK(live.x == 20);
      CHECK(live.y == 30);
      CHECK(live.width == 117);
      CHECK(live.height == 68);

      auto const committed = commitAbsoluteCanvasResizeDrag(live, 50, 30, true, 8);
      CHECK(committed.x == 24);
      CHECK(committed.y == 32);
      CHECK(committed.width == 120);
      CHECK(committed.height == 72);
    }

    SECTION("commit preserves non-grid-aligned measured minimums")
    {
      auto const start = AbsoluteCanvasRect{.x = 20, .y = 30, .width = 100, .height = 80};
      auto const live =
        updateAbsoluteCanvasResizeDrag(start, AbsoluteCanvasResizeCorner::BottomRight, -35, -47, 65, 33, true, 8);

      REQUIRE(live.width == 65);
      REQUIRE(live.height == 33);

      auto const committed = commitAbsoluteCanvasResizeDrag(live, 65, 33, true, 8);
      CHECK(committed.width == 65);
      CHECK(committed.height == 33);
    }
  }

  TEST_CASE("AbsoluteCanvasGeometry - resize drag saturates while keeping corner and minimum rules")
  {
    constexpr auto kMin = std::numeric_limits<std::int32_t>::min();
    constexpr auto kMax = std::numeric_limits<std::int32_t>::max();
    auto const start = AbsoluteCanvasRect{.x = kMin + 1, .y = kMin + 2, .width = kMax - 1, .height = kMax - 2};

    SECTION("top-left saturates origin and growth from the most negative offset")
    {
      auto const live =
        updateAbsoluteCanvasResizeDrag(start, AbsoluteCanvasResizeCorner::TopLeft, kMin, kMin, 40, 30, true, 8);
      CHECK(live.x == kMin);
      CHECK(live.y == kMin);
      CHECK(live.width == kMax);
      CHECK(live.height == kMax);
    }

    SECTION("top-right saturates growth and honors the measured minimum when shrinking")
    {
      auto const live =
        updateAbsoluteCanvasResizeDrag(start, AbsoluteCanvasResizeCorner::TopRight, kMax, kMax, 40, 35, false, 8);
      CHECK(live.x == start.x);
      CHECK(live.y == 1);
      CHECK(live.width == kMax);
      CHECK(live.height == 35);

      auto const committed = commitAbsoluteCanvasResizeDrag(live, 40, 35, true, 8);
      CHECK(committed.width == kMax - 7);
      CHECK(committed.height == 35);
    }
  }

  TEST_CASE("AbsoluteCanvasGeometry - keyboard nudges use the enabled grid step")
  {
    auto const start = AbsoluteCanvasRect{.x = 40, .y = 50, .width = 75, .height = 25};

    CHECK(nudgeAbsoluteCanvasRect(start, AbsoluteCanvasNudgeDirection::Left, true, 16).x == 24);
    CHECK(nudgeAbsoluteCanvasRect(start, AbsoluteCanvasNudgeDirection::Right, true, 16).x == 56);
    CHECK(nudgeAbsoluteCanvasRect(start, AbsoluteCanvasNudgeDirection::Up, false, 16).y == 49);
    CHECK(nudgeAbsoluteCanvasRect(start, AbsoluteCanvasNudgeDirection::Down, true, 16).y == 66);
  }

  TEST_CASE("AbsoluteCanvasGeometry - nudges saturate at coordinate limits")
  {
    constexpr auto kMin = std::numeric_limits<std::int32_t>::min();
    constexpr auto kMax = std::numeric_limits<std::int32_t>::max();
    auto const lower = AbsoluteCanvasRect{.x = kMin, .y = kMin + 1};
    auto const upper = AbsoluteCanvasRect{.x = kMax, .y = kMax - 1};

    CHECK(nudgeAbsoluteCanvasRect(lower, AbsoluteCanvasNudgeDirection::Left, false, 16).x == kMin);
    CHECK(nudgeAbsoluteCanvasRect(lower, AbsoluteCanvasNudgeDirection::Up, true, kMax).y == kMin);
    CHECK(nudgeAbsoluteCanvasRect(upper, AbsoluteCanvasNudgeDirection::Right, false, 16).x == kMax);
    CHECK(nudgeAbsoluteCanvasRect(upper, AbsoluteCanvasNudgeDirection::Down, true, kMax).y == kMax);
    CHECK(nudgeAbsoluteCanvasRect(upper, AbsoluteCanvasNudgeDirection::Left, false, 16).x == kMax - 1);
  }
} // namespace ao::uimodel::test
