// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/uimodel/library/track/ListMembershipChoices.h>

#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/rt/ListNode.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/WritableTagList.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/uimodel/library/track/TrackAuthoringSessions.h>
#include <ao/utility/UnicodeText.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ao::uimodel
{
  Result<std::vector<ListMembershipChoice>> listMembershipChoices(rt::LibrarySnapshot const& snapshot,
                                                                  std::span<TrackId const> const ids,
                                                                  rt::TextOrderingPolicy const* const ordering)
  {
    AO_EXPECTS(!ids.empty(), "Playlist membership requires a nonempty selection");
    auto const lists = snapshot.lists();
    auto targets = writableTagListTargets(lists, ordering);
    auto nested = std::unordered_set<ListId>{};

    for (auto const& list : lists)
    {
      if (list.parentId != kInvalidListId)
      {
        nested.insert(list.id);
      }
    }

    auto choices = std::vector<ListMembershipChoice>(targets.size());
    auto scoped = std::vector<ListId>{};
    auto indices = std::vector<std::size_t>{};
    using TagCount = std::pair<std::string, std::size_t>;
    auto optCounts = std::optional<std::vector<TagCount>>{};

    for (std::size_t i = 0; i < targets.size(); ++i)
    {
      auto& choice = choices[i];
      choice.target = std::move(targets[i]);

      if (nested.contains(choice.target.listId))
      {
        scoped.push_back(choice.target.listId);
        indices.push_back(i);
        continue;
      }

      if (!optCounts)
      {
        optCounts = snapshot.selectionTagCounts(ids);
      }

      auto tagRes = utility::normalizeUtf8Nfc(choice.target.tag);

      if (!tagRes)
      {
        return makeFailure(tagRes.error());
      }

      auto const match = std::ranges::lower_bound(*optCounts, *tagRes, {}, &TagCount::first);
      choice.memberCount = match != optCounts->end() && match->first == *tagRes ? match->second : 0;
      choice.scope = ListMembershipScope::Eligible;
    }

    if (!scoped.empty())
    {
      auto const counts = snapshot.selectionListCounts(ids, scoped);

      for (std::size_t i = 0; i < counts.size(); ++i)
      {
        if (auto const& optCount = counts[i]; optCount)
        {
          auto& choice = choices[indices[i]];
          choice.scope =
            optCount->inParent == ids.size() ? ListMembershipScope::Eligible : ListMembershipScope::OutsideParent;
          choice.memberCount = optCount->members;
        }
      }
    }

    return choices;
  }

  bool isSharedMembershipTag(rt::LibrarySnapshot const& snapshot, ListId const exceptListId, std::string_view const tag)
  {
    auto const tagRes = utility::normalizeUtf8Nfc(tag);

    if (!tagRes)
    {
      return false;
    }

    return std::ranges::any_of(snapshot.lists(),
                               [exceptListId, &tagRes](rt::ListNode const& list)
                               {
                                 return list.id != exceptListId &&
                                        rt::checkNormalizedListTagReference(list.expression, *tagRes).value_or(false);
                               });
  }

  bool isSelectionInListScope(rt::LibrarySnapshot const& snapshot,
                              ListId const parentId,
                              std::span<TrackId const> const ids)
  {
    AO_EXPECTS(!ids.empty(), "Playlist membership requires a nonempty selection");

    if (rt::isVirtualListId(parentId))
    {
      return true;
    }

    auto const counts = snapshot.selectionListCounts(ids, std::array{parentId});
    return counts.front() && counts.front()->members == ids.size();
  }
} // namespace ao::uimodel
