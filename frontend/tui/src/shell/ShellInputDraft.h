// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/uimodel/library/track/TrackFilter.h>

#include <string>

namespace ao::tui
{
  struct ShellInputDraft final
  {
    std::string text{};
    uimodel::TrackFilterSyntax syntax = uimodel::TrackFilterSyntax::Auto;

    bool operator==(ShellInputDraft const&) const = default;
  };
} // namespace ao::tui
