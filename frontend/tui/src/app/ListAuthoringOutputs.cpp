// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/app/ListAuthoringOutputs.h"

#include "tui/library/LibraryController.h"
#include "tui/list/ListAuthoringController.h"
#include <ao/CoreIds.h>
#include <ao/rt/Log.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/uimodel/library/presentation/ListPresentations.h>

namespace ao::tui
{
  ListAuthoringController::Outputs makeListAuthoringOutputs(uimodel::ListPresentations& presentations,
                                                            LibraryController& library)
  {
    return {
      .requestRefresh = {},
      .pinPlaylistOrder = [&presentations](ListId const listId)
      { presentations.setPresentationIdForList(listId, rt::BuiltinPreset::ListOrder); },
      .openCreatedList =
        [&library](ListId const listId)
      {
        if (auto const openRes = library.openList(listId); !openRes)
        {
          APP_LOG_WARN("TUI: failed to open the created List: {}", openRes.error().message);
        }
      },
    };
  }
} // namespace ao::tui
