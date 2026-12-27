// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/uimodel/layout/component/LayoutStatePromoter.h>

#include <ao/uimodel/layout/component/LayoutComponentState.h>
#include <ao/uimodel/layout/document/LayoutDocument.h>
#include <ao/uimodel/layout/document/LayoutNode.h>
#include <ao/uimodel/layout/document/LayoutPreparation.h>

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <utility>

namespace ao::uimodel
{
  namespace
  {
    constexpr std::string_view kPositionPercentStateKey = "positionPercent";
    constexpr std::string_view kSizeStateKey = "size";

    void writeResidualState(LayoutNode const& node, LayoutComponentStateDocument& stateDoc)
    {
      auto const promotedKey = node.type == kSplitComponentType ? kPositionPercentStateKey : kSizeStateKey;
      auto& residual = stateDoc.components.at(node.id);
      residual.state.erase(std::string{promotedKey});

      if (residual.state.empty())
      {
        stateDoc.components.erase(node.id);
        return;
      }

      residual.baselineHash = componentBaselineHash(node);
    }

    bool tryPromoteSplitState(LayoutNode& source, LayoutNode const& effective, LayoutComponentStateEntry const& entry)
    {
      auto const percentIt = entry.state.find(kPositionPercentStateKey);

      if (percentIt == entry.state.end() || !percentIt->second.isNumber())
      {
        return false;
      }

      if (source.type == "template" && effective.props.contains("position"))
      {
        source.props["position"] = LayoutValue{std::int64_t{-1}};
      }
      else
      {
        source.props.erase("position");
      }

      auto const percent = std::clamp(percentIt->second.asDouble(), 0.0, 1.0);
      source.props["initialPositionPercent"] = LayoutValue{percent};
      return true;
    }

    bool tryPromoteCollapsibleSplitState(LayoutNode& source, LayoutComponentStateEntry const& entry)
    {
      auto const sizeIt = entry.state.find(kSizeStateKey);
      auto const* const storedSize = sizeIt == entry.state.end() ? nullptr : sizeIt->second.getIf<std::int64_t>();

      if (storedSize == nullptr)
      {
        return false;
      }

      auto const size = std::max<std::int64_t>(50, *storedSize);
      source.props["position"] = LayoutValue{size};
      source.props.erase("initialPositionPercent");
      return true;
    }

    bool tryPromotePanelSize(LayoutNode& source,
                             LayoutNode const& effective,
                             LayoutComponentStateDocument const& stateDoc)
    {
      if (effective.type != kSplitComponentType && effective.type != kCollapsibleSplitComponentType)
      {
        return false;
      }

      auto const optEntry = resolveComponentState(stateDoc, effective);

      if (!optEntry)
      {
        return false;
      }

      return effective.type == kSplitComponentType ? tryPromoteSplitState(source, effective, *optEntry)
                                                   : tryPromoteCollapsibleSplitState(source, *optEntry);
    }
  } // namespace

  bool tryPromotePanelSizeDefaults(LayoutDocument& doc, LayoutComponentStateDocument& stateDoc)
  {
    if (stateDoc.components.empty())
    {
      return false;
    }

    auto candidate = doc;
    auto const preparedRes = prepareLayout(candidate);

    if (!preparedRes)
    {
      return false;
    }

    auto promotedSources = std::map<std::string_view, LayoutNode const*>{};
    visitLayoutInstances(candidate,
                         *preparedRes,
                         [&](LayoutNode& source, LayoutNode const& effective)
                         {
                           if (tryPromotePanelSize(source, effective, stateDoc))
                           {
                             promotedSources.emplace(effective.id, &source);
                           }
                         });

    if (promotedSources.empty())
    {
      return false;
    }

    auto const promotedRes = prepareLayout(candidate);

    if (!promotedRes)
    {
      return false;
    }

    visitLayoutInstances(candidate,
                         *promotedRes,
                         [&](LayoutNode const& source, LayoutNode const& effective)
                         {
                           if (auto const it = promotedSources.find(effective.id);
                               it != promotedSources.end() && it->second == &source)
                           {
                             writeResidualState(effective, stateDoc);
                             promotedSources.erase(it);
                           }
                         });

    doc = std::move(candidate);
    return true;
  }
} // namespace ao::uimodel
