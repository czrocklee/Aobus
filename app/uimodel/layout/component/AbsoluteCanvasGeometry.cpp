// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/uimodel/layout/component/AbsoluteCanvasGeometry.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>

namespace ao::uimodel
{
  namespace
  {
    constexpr int kCornerHitRadius = 10;
    constexpr auto kMinCoordinate = std::numeric_limits<std::int32_t>::min();
    constexpr auto kMaxCoordinate = std::numeric_limits<std::int32_t>::max();

    bool isCornerHit(std::int32_t cornerX, std::int32_t cornerY, double mouseX, double mouseY)
    {
      return std::abs(mouseX - static_cast<double>(cornerX)) <= kCornerHitRadius &&
             std::abs(mouseY - static_cast<double>(cornerY)) <= kCornerHitRadius;
    }

    std::int32_t saturateCoordinate(std::int64_t value, std::int32_t minimum = kMinCoordinate)
    {
      return static_cast<std::int32_t>(std::clamp<std::int64_t>(value, minimum, kMaxCoordinate));
    }

    // The value is at most a sum of two int32 coordinates; round before narrowing.
    std::int32_t snapCoordinate(std::int64_t value, bool snapToGrid, std::int32_t gridSize)
    {
      if (!snapToGrid || gridSize <= 0)
      {
        return saturateCoordinate(value);
      }

      auto const wideGrid = static_cast<std::int64_t>(gridSize);
      auto const shifted = value + (wideGrid / 2);
      auto quotient = shifted / wideGrid;

      if (shifted % wideGrid < 0)
      {
        --quotient; // Convert truncating division to floor division.
      }

      // The negative minimum divided toward zero is the first representable grid index.
      auto const boundedQuotient = std::clamp(quotient, kMinCoordinate / wideGrid, kMaxCoordinate / wideGrid);
      return static_cast<std::int32_t>(boundedQuotient * wideGrid);
    }
  } // namespace

  bool isAbsoluteCanvasBefore(std::int32_t zIndexA,
                              std::int32_t insertOrderA,
                              std::int32_t zIndexB,
                              std::int32_t insertOrderB)
  {
    if (zIndexA != zIndexB)
    {
      return zIndexA < zIndexB;
    }

    return insertOrderA < insertOrderB;
  }

  bool isAbsoluteCanvasBefore(AbsoluteCanvasItem const& itemA, AbsoluteCanvasItem const& itemB)
  {
    return isAbsoluteCanvasBefore(itemA.zIndex, itemA.insertOrder, itemB.zIndex, itemB.insertOrder);
  }

  std::optional<std::size_t> hitTestAbsoluteCanvas(std::span<AbsoluteCanvasItem const> items,
                                                   std::int32_t xPosition,
                                                   std::int32_t yPosition)
  {
    auto optHitIndex = std::optional<std::size_t>{};

    for (std::size_t index = 0; index < items.size(); ++index)
    {
      auto const& item = items[index];
      auto const& rect = item.rect;
      auto const right = static_cast<std::int64_t>(rect.x) + rect.width;
      auto const bottom = static_cast<std::int64_t>(rect.y) + rect.height;

      if (xPosition < rect.x || xPosition > right || yPosition < rect.y || yPosition > bottom)
      {
        continue;
      }

      if (!optHitIndex || isAbsoluteCanvasBefore(items[*optHitIndex], item))
      {
        optHitIndex = index;
      }
    }

    return optHitIndex;
  }

  AbsoluteCanvasResizeCorner detectAbsoluteCanvasResizeCorner(std::int32_t width,
                                                              std::int32_t height,
                                                              double relX,
                                                              double relY)
  {
    if (isCornerHit(0, 0, relX, relY))
    {
      return AbsoluteCanvasResizeCorner::TopLeft;
    }

    if (isCornerHit(width, 0, relX, relY))
    {
      return AbsoluteCanvasResizeCorner::TopRight;
    }

    if (isCornerHit(0, height, relX, relY))
    {
      return AbsoluteCanvasResizeCorner::BottomLeft;
    }

    if (isCornerHit(width, height, relX, relY))
    {
      return AbsoluteCanvasResizeCorner::BottomRight;
    }

    return AbsoluteCanvasResizeCorner::None;
  }

  std::int32_t snapAbsoluteCanvasValue(std::int32_t value, bool snapToGrid, std::int32_t gridSize)
  {
    return snapCoordinate(value, snapToGrid, gridSize);
  }

  AbsoluteCanvasRect updateAbsoluteCanvasMoveDrag(AbsoluteCanvasRect startRect,
                                                  std::int32_t offsetX,
                                                  std::int32_t offsetY)
  {
    startRect.x = saturateCoordinate(static_cast<std::int64_t>(startRect.x) + offsetX);
    startRect.y = saturateCoordinate(static_cast<std::int64_t>(startRect.y) + offsetY);
    return startRect;
  }

  AbsoluteCanvasRect commitAbsoluteCanvasMoveDrag(AbsoluteCanvasRect startRect,
                                                  std::int32_t offsetX,
                                                  std::int32_t offsetY,
                                                  bool snapToGrid,
                                                  std::int32_t gridSize)
  {
    startRect.x = snapCoordinate(static_cast<std::int64_t>(startRect.x) + offsetX, snapToGrid, gridSize);
    startRect.y = snapCoordinate(static_cast<std::int64_t>(startRect.y) + offsetY, snapToGrid, gridSize);
    return startRect;
  }

  AbsoluteCanvasRect updateAbsoluteCanvasResizeDrag(AbsoluteCanvasRect startRect,
                                                    AbsoluteCanvasResizeCorner corner,
                                                    std::int32_t offsetX,
                                                    std::int32_t offsetY,
                                                    std::int32_t minWidth,
                                                    std::int32_t minHeight,
                                                    bool snapToGrid,
                                                    std::int32_t gridSize)
  {
    auto rect = startRect;
    auto const deltaX = static_cast<std::int64_t>(offsetX);

    switch (auto const deltaY = static_cast<std::int64_t>(offsetY); corner)
    {
      case AbsoluteCanvasResizeCorner::TopLeft:
        rect.x = snapCoordinate(startRect.x + deltaX, snapToGrid, gridSize);
        rect.y = snapCoordinate(startRect.y + deltaY, snapToGrid, gridSize);
        rect.width = saturateCoordinate(startRect.width - deltaX, minWidth);
        rect.height = saturateCoordinate(startRect.height - deltaY, minHeight);
        break;

      case AbsoluteCanvasResizeCorner::TopRight:
        rect.y = snapCoordinate(startRect.y + deltaY, snapToGrid, gridSize);
        rect.width = saturateCoordinate(startRect.width + deltaX, minWidth);
        rect.height = saturateCoordinate(startRect.height - deltaY, minHeight);
        break;

      case AbsoluteCanvasResizeCorner::BottomLeft:
        rect.x = snapCoordinate(startRect.x + deltaX, snapToGrid, gridSize);
        rect.width = saturateCoordinate(startRect.width - deltaX, minWidth);
        rect.height = saturateCoordinate(startRect.height + deltaY, minHeight);
        break;

      case AbsoluteCanvasResizeCorner::BottomRight:
        rect.width = saturateCoordinate(startRect.width + deltaX, minWidth);
        rect.height = saturateCoordinate(startRect.height + deltaY, minHeight);
        break;

      case AbsoluteCanvasResizeCorner::None:
      default: break;
    }

    return rect;
  }

  AbsoluteCanvasRect commitAbsoluteCanvasResizeDrag(AbsoluteCanvasRect rect,
                                                    std::int32_t minWidth,
                                                    std::int32_t minHeight,
                                                    bool snapToGrid,
                                                    std::int32_t gridSize)
  {
    rect.x = snapAbsoluteCanvasValue(rect.x, snapToGrid, gridSize);
    rect.y = snapAbsoluteCanvasValue(rect.y, snapToGrid, gridSize);
    rect.width = std::max(minWidth, snapAbsoluteCanvasValue(rect.width, snapToGrid, gridSize));
    rect.height = std::max(minHeight, snapAbsoluteCanvasValue(rect.height, snapToGrid, gridSize));
    return rect;
  }

  AbsoluteCanvasRect nudgeAbsoluteCanvasRect(AbsoluteCanvasRect rect,
                                             AbsoluteCanvasNudgeDirection direction,
                                             bool snapToGrid,
                                             std::int32_t gridSize)
  {
    std::int64_t const step = snapToGrid && gridSize > 0 ? gridSize : 1;

    switch (direction)
    {
      case AbsoluteCanvasNudgeDirection::Up: rect.y = saturateCoordinate(rect.y - step); break;
      case AbsoluteCanvasNudgeDirection::Down: rect.y = saturateCoordinate(rect.y + step); break;
      case AbsoluteCanvasNudgeDirection::Left: rect.x = saturateCoordinate(rect.x - step); break;
      case AbsoluteCanvasNudgeDirection::Right: rect.x = saturateCoordinate(rect.x + step); break;
    }

    return rect;
  }
} // namespace ao::uimodel
