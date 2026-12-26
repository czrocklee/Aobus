// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>
#include <ao/async/Signal.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/library/LibraryChanges.h>

#include <algorithm>
#include <map>
#include <memory>
#include <ranges>
#include <span>
#include <vector>

namespace ao::uimodel
{
  // The first observer can persist the whole map or destroy its owner. Retain the signal through the batch.
  template<typename Value>
  void pruneChangedLists(std::map<ListId, Value>& entries,
                         rt::LibraryChangeSet const& changeSet,
                         std::shared_ptr<async::Signal<ListId>> const changedPtr)
  {
    auto removedListIds = std::vector<ListId>{};

    if (changeSet.libraryReset)
    {
      removedListIds.append_range(entries | std::views::keys);
      entries.clear();
    }
    else
    {
      removedListIds.reserve(changeSet.listsDeleted.size());

      for (auto const listId : changeSet.listsDeleted)
      {
        if (entries.erase(listId) > 0)
        {
          removedListIds.push_back(listId);
        }
      }
    }

    for (auto const listId : removedListIds)
    {
      changedPtr->emit(listId);
    }
  }

  /**
   * A virtual id references no user-created list, so it is kept without
   * appearing in @p knownListIds. Both presentation stores share this rule:
   * their restore paths install state that outlived the process, and neither
   * receives a LibraryChanges deletion for a list removed while it was down.
   */
  template<typename Value>
  void retainKnownLists(std::map<ListId, Value>& entries, std::span<ListId const> const knownListIds)
  {
    std::erase_if(entries,
                  [knownListIds](auto const& entry)
                  { return !rt::isVirtualListId(entry.first) && !std::ranges::contains(knownListIds, entry.first); });
  }

  /**
   * Both presentation schemas apply this to a document saved for another
   * library, whose list ids name unrelated lists here; a virtual id names the
   * same view in every library.
   */
  template<typename Value>
  void retainVirtualLists(std::map<ListId, Value>& entries)
  {
    std::erase_if(entries, [](auto const& entry) { return !rt::isVirtualListId(entry.first); });
  }
} // namespace ao::uimodel
