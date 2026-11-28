// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/uimodel/library/presentation/TrackColumnWidthSolver.h>

#include <ao/rt/TrackField.h>
#include <ao/uimodel/library/presentation/TrackColumnDefaults.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

namespace ao::uimodel
{
  namespace
  {
    constexpr double kWeightScale = 1000.0;
    constexpr double kMinimumCanonicalWeight = 1.0 / kWeightScale;

    double roundedWeight(double value)
    {
      if (value < kMinimumCanonicalWeight)
      {
        return kMinimumCanonicalWeight;
      }

      if (value >= std::numeric_limits<double>::max() / kWeightScale)
      {
        return value;
      }

      return std::max(kMinimumCanonicalWeight, std::round(value * kWeightScale) / kWeightScale);
    }

    std::int32_t normalizedMinimumWidth(TrackColumnSolveSpec const& spec)
    {
      if (spec.minimumWidth <= 0 && spec.fixedWidth > 0 &&
          trackColumnDefaults(spec.field).sizing == TrackColumnSizing::Flexible)
      {
        // Zero would drop the fixed override when converting widths back into specs.
        return 1;
      }

      return std::max(0, spec.minimumWidth);
    }

    std::int32_t normalizedDefaultWidth(TrackColumnSolveSpec const& spec)
    {
      return std::max(normalizedMinimumWidth(spec), spec.defaultWidth);
    }

    double effectiveWeight(TrackColumnSolveSpec const& spec)
    {
      if (spec.weight > 0.0 && std::isfinite(spec.weight))
      {
        return spec.weight;
      }

      auto const fallback = trackColumnDefaults(spec.field).weight;
      return fallback > 0.0 && std::isfinite(fallback) ? fallback : 1.0;
    }

    std::int32_t effectiveFixedWidth(TrackColumnSolveSpec const& spec)
    {
      auto const preferred = spec.fixedWidth > 0 ? spec.fixedWidth : normalizedDefaultWidth(spec);
      return std::max(normalizedMinimumWidth(spec), preferred);
    }

    bool hasFixedWidth(TrackColumnSolveSpec const& spec)
    {
      return trackColumnDefaults(spec.field).sizing == TrackColumnSizing::Fixed || spec.fixedWidth > 0;
    }

    std::vector<std::int32_t> allocateByWeight(std::span<std::size_t const> indices,
                                               std::int32_t amount,
                                               std::span<TrackColumnSolveSpec const> specs)
    {
      auto shares = std::vector<std::int32_t>(indices.size(), 0);

      if (indices.empty() || amount <= 0)
      {
        return shares;
      }

      double totalWeight = 0.0;
      double maximumWeight = 0.0;

      for (auto const index : indices)
      {
        auto const weight = effectiveWeight(specs[index]);
        totalWeight += weight;
        maximumWeight = std::max(maximumWeight, weight);
      }

      // Division can round the product limit up, so equality also needs scaling.
      auto const directAllocationIsSafe =
        std::isfinite(totalWeight) && maximumWeight < std::numeric_limits<double>::max() / amount;
      double scaledTotalWeight = 0.0;

      if (!directAllocationIsSafe)
      {
        for (auto const index : indices)
        {
          scaledTotalWeight += effectiveWeight(specs[index]) / maximumWeight;
        }
      }

      std::int32_t assigned = 0;
      auto fractions = std::vector<double>(indices.size(), 0.0);

      for (std::size_t index = 0; index < indices.size(); ++index)
      {
        auto const weight = effectiveWeight(specs[indices[index]]);
        auto const exactShare = directAllocationIsSafe
                                  ? (static_cast<double>(amount) * weight) / totalWeight
                                  : (static_cast<double>(amount) * (weight / maximumWeight)) / scaledTotalWeight;
        auto const share = static_cast<std::int32_t>(std::floor(exactShare));
        shares[index] = share;
        fractions[index] = exactShare - static_cast<double>(share);
        assigned += share;
      }

      // Leftover units go to the largest fractional parts, earlier columns
      // first on ties. Handing them out by position instead lets a column
      // whose exact share is whole gain a unit, so a width committed as a
      // weight would not reproject to the width that produced it.
      auto order = std::vector<std::size_t>(indices.size());

      for (std::size_t index = 0; index < order.size(); ++index)
      {
        order[index] = index;
      }

      std::ranges::stable_sort(
        order, std::ranges::greater{}, [&](std::size_t const index) { return fractions[index]; });

      for (std::int32_t remainder = amount - assigned, next = 0; remainder > 0; --remainder, ++next)
      {
        ++shares[order[static_cast<std::size_t>(next) % order.size()]];
      }

      return shares;
    }

    std::int32_t growColumns(std::vector<std::int32_t>& widths,
                             std::span<std::size_t const> indices,
                             std::int32_t remaining,
                             std::span<TrackColumnSolveSpec const> specs)
    {
      if (remaining <= 0 || indices.empty())
      {
        return remaining;
      }

      constexpr std::int32_t kMaximumWidth = std::numeric_limits<std::int32_t>::max();
      auto active = std::vector<std::size_t>{};
      auto const isFull = [&](std::size_t const index) { return widths[index] == kMaximumWidth; };
      auto const removeFullColumns = [&]
      {
        // Borrow the original indices until some recipient actually saturates.
        if (active.empty())
        {
          active.assign(indices.begin(), indices.end());
        }

        std::erase_if(active, isFull);
        indices = active;
      };

      if (std::ranges::any_of(indices, isFull))
      {
        removeFullColumns();
      }

      while (remaining > 0 && !indices.empty())
      {
        auto const shares = allocateByWeight(indices, remaining, specs);
        bool clamped = false;

        for (std::size_t shareIndex = 0; shareIndex < indices.size(); ++shareIndex)
        {
          auto const index = indices[shareIndex];

          if (auto const capacity = kMaximumWidth - widths[index]; shares[shareIndex] > capacity)
          {
            widths[index] = kMaximumWidth;
            remaining -= capacity;
            clamped = true;
          }
        }

        if (!clamped)
        {
          for (std::size_t shareIndex = 0; shareIndex < indices.size(); ++shareIndex)
          {
            widths[indices[shareIndex]] += shares[shareIndex];
          }

          return 0;
        }

        // Reapportion the remaining width by weight among the recipients that still have room.
        removeFullColumns();
      }

      return remaining;
    }

    std::int32_t shrinkColumns(std::vector<std::int32_t>& widths,
                               std::span<std::size_t const> indices,
                               std::int32_t amount,
                               std::span<TrackColumnSolveSpec const> specs)
    {
      std::int32_t remaining = amount;
      auto active = std::vector<std::size_t>{indices.begin(), indices.end()};

      // Exhausted donors must not receive the remainder while another donor
      // still has capacity; later iterations already drop exhausted columns.
      std::erase_if(
        active, [&](std::size_t const index) { return widths[index] <= normalizedMinimumWidth(specs[index]); });

      while (remaining > 0 && !active.empty())
      {
        auto const shares = allocateByWeight(active, remaining, specs);
        std::int32_t consumed = 0;
        auto nextActive = std::vector<std::size_t>{};
        nextActive.reserve(active.size());

        for (std::size_t shareIndex = 0; shareIndex < active.size(); ++shareIndex)
        {
          auto const index = active[shareIndex];
          auto const capacity = std::max(0, widths[index] - normalizedMinimumWidth(specs[index]));
          auto const reduction = std::min(capacity, shares[shareIndex]);
          widths[index] -= reduction;
          consumed += reduction;

          if (capacity > reduction)
          {
            nextActive.push_back(index);
          }
        }

        if (consumed == 0)
        {
          break;
        }

        remaining -= consumed;
        active = std::move(nextActive);
      }

      return remaining;
    }

    std::vector<std::size_t> flexibleFieldIndices(std::span<TrackColumnSolveSpec const> specs,
                                                  std::size_t const begin,
                                                  std::size_t const end)
    {
      auto indices = std::vector<std::size_t>{};

      for (auto index = begin; index < end; ++index)
      {
        if (!hasFixedWidth(specs[index]))
        {
          indices.push_back(index);
        }
      }

      return indices;
    }

    std::vector<TrackColumnState> mergeVisibleTrackColumnLayout(std::span<TrackColumnState const> storedLayout,
                                                                std::span<TrackColumnState const> visibleLayout)
    {
      auto merged = std::vector<TrackColumnState>{};
      merged.reserve(storedLayout.size() + visibleLayout.size());
      auto nextVisible = visibleLayout.begin();

      for (auto const& stored : storedLayout)
      {
        auto const participates = std::ranges::contains(visibleLayout, stored.field, &TrackColumnState::field);

        if (!participates)
        {
          merged.push_back(stored);
          continue;
        }

        // Visibility-only entries do not supply a slot for the reordered columns.
        if (stored.hasPosition() && nextVisible != visibleLayout.end())
        {
          merged.push_back(*nextVisible);
          ++nextVisible;
        }
      }

      merged.insert(merged.end(), nextVisible, visibleLayout.end());
      return merged;
    }
  } // namespace

  std::vector<TrackColumnSolveSpec> pixelTrackColumnSpecs(std::span<rt::TrackField const> fields,
                                                          std::span<TrackColumnState const> storedLayout)
  {
    auto specs = std::vector<TrackColumnSolveSpec>{};
    specs.reserve(fields.size());

    for (auto const field : fields)
    {
      auto const defaults = trackColumnDefaults(field);
      auto const defaultWidth = std::max(defaults.minimumWidth, defaults.width);
      auto spec =
        TrackColumnSolveSpec{.field = field, .defaultWidth = defaultWidth, .minimumWidth = defaults.minimumWidth};
      auto const stateIt = std::ranges::find(storedLayout, field, &TrackColumnState::field);

      if (defaults.sizing == TrackColumnSizing::Fixed)
      {
        spec.fixedWidth = stateIt != storedLayout.end() && stateIt->width > 0 ? stateIt->width : -1;
      }
      else
      {
        spec.weight = stateIt != storedLayout.end() && stateIt->weight > 0.0 ? stateIt->weight : -1.0;
      }

      specs.push_back(spec);
    }

    return specs;
  }

  std::vector<std::int32_t> solveTrackColumnWidths(std::span<TrackColumnSolveSpec const> specs,
                                                   std::int32_t viewportWidth)
  {
    auto widths = std::vector<std::int32_t>{};
    widths.reserve(specs.size());

    if (viewportWidth <= 0)
    {
      for (auto const& spec : specs)
      {
        widths.push_back(hasFixedWidth(spec) ? effectiveFixedWidth(spec) : normalizedDefaultWidth(spec));
      }

      return widths;
    }

    widths.assign(specs.size(), 0);
    auto flexibleIndices = std::vector<std::size_t>{};
    std::int64_t fixedWidth = 0;
    std::int64_t flexibleMinWidth = 0;

    for (std::size_t index = 0; index < specs.size(); ++index)
    {
      if (auto const& spec = specs[index]; hasFixedWidth(spec))
      {
        widths[index] = effectiveFixedWidth(spec);
        fixedWidth += widths[index];
      }
      else
      {
        flexibleIndices.push_back(index);
        flexibleMinWidth += normalizedMinimumWidth(spec);
      }
    }

    if (flexibleIndices.empty())
    {
      return widths;
    }

    auto const remainingWidthCandidate = static_cast<std::int64_t>(viewportWidth) - fixedWidth;

    if (remainingWidthCandidate <= flexibleMinWidth)
    {
      for (auto const index : flexibleIndices)
      {
        widths[index] = normalizedMinimumWidth(specs[index]);
      }

      return widths;
    }

    auto remainingWidth = static_cast<std::int32_t>(remainingWidthCandidate);
    auto active = flexibleIndices;

    while (!active.empty())
    {
      auto const shares = allocateByWeight(active, remainingWidth, specs);
      bool clamped = false;
      auto nextActive = std::vector<std::size_t>{};
      nextActive.reserve(active.size());

      for (std::size_t shareIndex = 0; shareIndex < active.size(); ++shareIndex)
      {
        auto const columnIndex = active[shareIndex];
        auto const minWidth = normalizedMinimumWidth(specs[columnIndex]);

        if (shares[shareIndex] < minWidth)
        {
          widths[columnIndex] = minWidth;
          remainingWidth -= minWidth;
          clamped = true;
        }
        else
        {
          nextActive.push_back(columnIndex);
        }
      }

      if (!clamped)
      {
        for (std::size_t shareIndex = 0; shareIndex < active.size(); ++shareIndex)
        {
          widths[active[shareIndex]] = shares[shareIndex];
        }

        break;
      }

      active = std::move(nextActive);
    }

    return widths;
  }

  std::vector<TrackColumnSolveSpec> specsFromWidths(std::span<TrackColumnSolveSpec const> priorSpecs,
                                                    std::span<std::int32_t const> widths)
  {
    auto specs = std::vector<TrackColumnSolveSpec>{priorSpecs.begin(), priorSpecs.end()};

    if (specs.size() != widths.size())
    {
      return specs;
    }

    auto flexibleIndices = std::vector<std::size_t>{};
    std::int64_t flexibleWidth = 0;

    for (std::size_t index = 0; index < specs.size(); ++index)
    {
      auto const clampedWidth = std::max(widths[index], normalizedMinimumWidth(specs[index]));

      if (hasFixedWidth(specs[index]))
      {
        specs[index].fixedWidth = clampedWidth;
        specs[index].weight = -1.0;
      }
      else
      {
        flexibleIndices.push_back(index);
        flexibleWidth += clampedWidth;
        specs[index].fixedWidth = -1;
      }
    }

    if (flexibleWidth <= 0)
    {
      return specs;
    }

    auto const flexibleCount = static_cast<double>(flexibleIndices.size());

    for (auto const index : flexibleIndices)
    {
      auto const clampedWidth = std::max(widths[index], normalizedMinimumWidth(specs[index]));
      specs[index].weight =
        roundedWeight((static_cast<double>(clampedWidth) * flexibleCount) / static_cast<double>(flexibleWidth));
    }

    return specs;
  }

  std::vector<TrackColumnSolveSpec> resizeTrackColumnSpecs(std::span<TrackColumnSolveSpec const> specs,
                                                           rt::TrackField resizedField,
                                                           std::int32_t targetWidth,
                                                           std::int32_t viewportWidth)
  {
    auto resizedIt = std::ranges::find(specs, resizedField, &TrackColumnSolveSpec::field);

    if (resizedIt == specs.end())
    {
      return {specs.begin(), specs.end()};
    }

    auto const resizedIndex = static_cast<std::size_t>(std::distance(specs.begin(), resizedIt));
    auto widths = solveTrackColumnWidths(specs, viewportWidth);
    auto const minTarget = normalizedMinimumWidth(*resizedIt);
    auto clampedTarget = std::max(targetWidth, minTarget);

    if (!hasFixedWidth(*resizedIt))
    {
      std::int64_t otherFixedWidth = 0;
      std::int64_t otherFlexibleMinWidth = 0;
      bool hasOtherFlexible = false;

      for (std::size_t index = 0; index < specs.size(); ++index)
      {
        if (index == resizedIndex)
        {
          continue;
        }

        if (hasFixedWidth(specs[index]))
        {
          otherFixedWidth += widths[index];
        }
        else
        {
          otherFlexibleMinWidth += normalizedMinimumWidth(specs[index]);
          hasOtherFlexible = true;
        }
      }

      auto const maxTarget = static_cast<std::int32_t>(std::max<std::int64_t>(
        minTarget, static_cast<std::int64_t>(viewportWidth) - otherFixedWidth - otherFlexibleMinWidth));
      auto const minFeasibleTarget = hasOtherFlexible ? minTarget : maxTarget;
      clampedTarget = std::clamp(clampedTarget, minFeasibleTarget, maxTarget);
    }

    auto const delta = clampedTarget - widths[resizedIndex];
    widths[resizedIndex] = clampedTarget;

    auto const rightFlex = flexibleFieldIndices(specs, resizedIndex + 1, specs.size());
    auto const leftFlex = flexibleFieldIndices(specs, 0, resizedIndex);

    if (delta > 0)
    {
      auto remainingDelta = shrinkColumns(widths, rightFlex, delta, specs);
      std::ignore = shrinkColumns(widths, leftFlex, remainingDelta, specs);
    }
    else if (delta < 0)
    {
      auto const remainingGrowth = growColumns(widths, rightFlex, -delta, specs);
      std::ignore = growColumns(widths, leftFlex, remainingGrowth, specs);
    }

    return specsFromWidths(specs, widths);
  }

  TrackColumnState canonicalTrackColumnState(TrackColumnSolveSpec const& spec)
  {
    if (hasFixedWidth(spec))
    {
      return TrackColumnState{.field = spec.field, .width = effectiveFixedWidth(spec), .weight = -1.0};
    }

    return TrackColumnState{.field = spec.field, .width = -1, .weight = roundedWeight(effectiveWeight(spec))};
  }

  std::vector<TrackColumnState> mergeVisibleTrackColumnSpecs(std::span<TrackColumnState const> storedLayout,
                                                             std::span<TrackColumnSolveSpec const> visibleSpecs)
  {
    auto visibleLayout = std::vector<TrackColumnState>{};
    visibleLayout.reserve(visibleSpecs.size());

    for (auto const& spec : visibleSpecs)
    {
      auto column = canonicalTrackColumnState(spec);

      // Geometry edits neither invent user choices nor transfer them by slot.
      if (auto const prior = std::ranges::find(storedLayout, spec.field, &TrackColumnState::field);
          prior != storedLayout.end())
      {
        column.visibility = prior->visibility;
      }

      visibleLayout.push_back(column);
    }

    return mergeVisibleTrackColumnLayout(storedLayout, visibleLayout);
  }
} // namespace ao::uimodel
