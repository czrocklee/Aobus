// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <CLI/App.hpp>
#include <CLI/Option.hpp>

#include <string>
#include <utility>

namespace ao::cli
{
  /**
   * Adds a presence flag whose callers test `count() > 0`.
   *
   * Disabling overrides rejects negations rather than counting them as present.
   * Run binds a spelling check to these long-only flags for CLI11's remaining
   * exceptions: an explicitly empty value and the `{}` default-value marker.
   */
  inline CLI::Option* addBooleanFlag(CLI::App& cmd, std::string name, std::string description)
  {
    return cmd.add_flag(std::move(name), std::move(description))->disable_flag_override();
  }
} // namespace ao::cli
