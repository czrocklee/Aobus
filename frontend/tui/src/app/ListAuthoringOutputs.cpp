// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/app/ListAuthoringOutputs.h"

#include "tui/library/LibraryController.h"
#include "tui/list/ListAuthoringController.h"
#include "tui/shell/ShellInteractionModel.h"
#include <ao/CoreIds.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/Log.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/uimodel/library/presentation/ListPresentations.h>

#include <ftxui/screen/terminal.hpp>

#include <span>

namespace ao::tui
{
  ListAuthoringController::Outputs makeListAuthoringOutputs(rt::AppRuntime& runtime,
                                                            uimodel::ListPresentations& presentations,
                                                            LibraryController& library,
                                                            ShellInteractionModel& shell)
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
      .openPlaylist =
        [&runtime, &library, &shell](ListId const listId, std::span<TrackId const> const tracks)
      {
        auto openRes = library.openPlaylist(runtime.sources(), listId, tracks);

        if (openRes)
        {
          shell.focusTracks();
        }

        return openRes;
      },
      .textOrderingPolicy = [&runtime] { return runtime.textOrderingPolicy(); },
      .terminalSize =
        []
      {
        auto const size = ftxui::Terminal::Size();
        return ListAuthoringController::TerminalSize{.columns = size.dimx, .rows = size.dimy};
      },
    };
  }
} // namespace ao::tui
