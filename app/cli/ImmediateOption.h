// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace CLI
{
  class App;
  class ArgumentMismatch;
}

namespace ao::cli
{
  std::string_view recognizedOptionToken(std::vector<std::string> const& remaining,
                                         std::span<std::string const> original);
  [[noreturn]] void throwArgumentMismatch(CLI::ArgumentMismatch error);
  void bindBooleanFlagChecks(CLI::App& app,
                             std::vector<std::string> const& remaining,
                             std::span<std::string const> original);
} // namespace ao::cli
