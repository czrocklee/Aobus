// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "tui/list/ListAuthoringController.h"

namespace ao::uimodel
{
  class ListPresentations;
}

namespace ao::tui
{
  class LibraryController;

  ListAuthoringController::Outputs makeListAuthoringOutputs(uimodel::ListPresentations& presentations,
                                                            LibraryController& library);
} // namespace ao::tui
