// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "tui/list/ListAuthoringController.h"

namespace ao::rt
{
  class AppRuntime;
}

namespace ao::uimodel
{
  class ListPresentations;
}

namespace ao::tui
{
  class LibraryController;
  class ShellInteractionModel;

  ListAuthoringController::Outputs makeListAuthoringOutputs(rt::AppRuntime& runtime,
                                                            uimodel::ListPresentations& presentations,
                                                            LibraryController& library,
                                                            ShellInteractionModel& shell);
} // namespace ao::tui
