// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <optional>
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
  // An attached empty operand is present, unlike a bare option.
  std::optional<std::string_view> attachedOptionValue(std::vector<std::string> const& remaining,
                                                      std::span<std::string const> original);
  [[noreturn]] void throwArgumentMismatch(CLI::ArgumentMismatch error);
  void checkRequiredValue(CLI::App const& app, std::string const& option, std::string_view value);
  void bindBooleanFlagChecks(CLI::App& app,
                             std::vector<std::string> const& remaining,
                             std::span<std::string const> original);
} // namespace ao::cli
