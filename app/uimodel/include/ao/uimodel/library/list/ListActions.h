// SPDX-License-Identifier: MIT

#pragma once

#include <ao/CoreIds.h>

namespace ao::uimodel
{
  struct ListActionViewState final
  {
    bool canCreate = false;
    bool canEdit = false;
    bool canDelete = false;
    bool canDeleteSubtree = false;
  };

  ListActionViewState describeListActions(ListId selectedListId, bool selectedListHasChildren);
  ListId parentForNewSmartList(ListId selectedListId);
} // namespace ao::uimodel
