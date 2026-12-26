// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/uimodel/library/list/ListTreeProjection.h>

#include <ao/CoreIds.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/ListNode.h>
#include <ao/rt/VirtualListIds.h>

#include <algorithm>
#include <cstdint>
#include <map>
#include <set>
#include <span>
#include <vector>

namespace ao::uimodel
{
  namespace
  {
    enum class ParentVisitState : std::uint8_t
    {
      Unvisited,
      Visiting,
      Done,
    };

    void repairParentLinks(ListTreeProjection& projection)
    {
      auto visitStates = std::map<ListId, ParentVisitState>{};

      for (auto& [id, row] : projection.rowsById)
      {
        if (rt::isVirtualListId(row.parentId) || row.parentId == id || !projection.rowsById.contains(row.parentId))
        {
          row.parentId = kInvalidListId;
        }

        visitStates.emplace(id, ParentVisitState::Unvisited);
      }

      for (auto const& [startId, state] : visitStates)
      {
        if (state != ParentVisitState::Unvisited)
        {
          continue;
        }

        auto path = std::vector<ListId>{};
        auto currentId = startId;

        while (currentId != kInvalidListId && visitStates.at(currentId) == ParentVisitState::Unvisited)
        {
          visitStates.at(currentId) = ParentVisitState::Visiting;
          path.push_back(currentId);
          currentId = projection.rowsById.at(currentId).parentId;
        }

        if (currentId != kInvalidListId && visitStates.at(currentId) == ParentVisitState::Visiting)
        {
          if (auto const cycleBegin = std::ranges::find(path, currentId); cycleBegin != path.end())
          {
            auto const cycleRoot = *std::ranges::min_element(cycleBegin, path.end());
            projection.rowsById.at(cycleRoot).parentId = kInvalidListId;
          }
        }

        for (auto const id : path)
        {
          visitStates.at(id) = ParentVisitState::Done;
        }
      }
    }
  } // namespace

  std::vector<ListId> listTreeAncestorIds(ListTreeProjection const& projection, ListId id)
  {
    auto ancestors = std::vector<ListId>{};
    auto visited = std::set<ListId>{};
    auto row = projection.rowsById.find(id);

    while (row != projection.rowsById.end())
    {
      auto const parentId = row->second.parentId;

      if (parentId == kInvalidListId || parentId == id || !visited.insert(parentId).second)
      {
        break;
      }

      ancestors.push_back(parentId);
      row = projection.rowsById.find(parentId);
    }

    return ancestors;
  }

  ListTreeProjection buildListTreeProjection(i18n::MessageCatalog const& textCatalog,
                                             std::span<rt::ListNode const> snapshot)
  {
    auto projection = ListTreeProjection{};

    projection.rowsById.emplace(
      rt::kAllTracksListId,
      ListTreeProjectionRow{
        .id = rt::kAllTracksListId,
        .parentId = kInvalidListId,
        .name = std::string{i18n::requiredText(textCatalog, i18n::SharedMessageId::LibraryAllTracks)},
        .isSystem = true,
      });
    projection.rootIds.push_back(rt::kAllTracksListId);

    for (auto const& node : snapshot)
    {
      projection.rowsById.emplace(node.id,
                                  ListTreeProjectionRow{
                                    .id = node.id,
                                    .parentId = node.parentId,
                                    .name = node.name,
                                    .localExpression = node.expression,
                                  });
    }

    repairParentLinks(projection);

    for (auto const& [id, row] : projection.rowsById)
    {
      if (id == rt::kAllTracksListId)
      {
        continue;
      }

      if (row.parentId == kInvalidListId)
      {
        projection.rootIds.push_back(id);
      }
      else
      {
        projection.rowsById.at(row.parentId).childIds.push_back(id);
      }
    }

    return projection;
  }
} // namespace ao::uimodel
