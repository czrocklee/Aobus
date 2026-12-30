// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "cli/ImmediateOption.h"

#include <ao/Contract.h>

#include <CLI/App.hpp>
#include <CLI/Error.hpp>
#include <CLI/Option.hpp>
#include <CLI/Version.hpp>

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ao::cli
{
  // App::_parse_arg pops a recognized long-only option before its immediate zero-arity
  // callback. Child commands use the same reversed vector. A dotted or grouped spelling
  // changes the recognized name, but the remaining prefix still ends before its original slot.
  static_assert(std::string_view{CLI11_VERSION} == "2.7.2", "Recheck CLI11's parse cursor and operand classifier");

  std::optional<std::string_view> attachedOptionValue(std::vector<std::string> const& remaining,
                                                      std::span<std::string const> original)
  {
    AO_INVARIANT(remaining.size() < original.size(), "recognized option must have an original argv slot");
    auto const token = std::string_view{original[remaining.size()]};
    auto const separator = token.find(token.starts_with('/') ? ':' : '=');
    return separator == std::string_view::npos ? std::nullopt : std::optional{token.substr(separator + 1)};
  }

  [[noreturn]] void throwArgumentMismatch(CLI::ArgumentMismatch error)
  {
    AO_EXCEPTION_CARRIER(ForeignCallbackAdapter);
    throw error;
  }

  void checkRequiredValue(CLI::App const& app, std::string const& option, std::string_view value)
  {
    auto const name = value.substr(0, value.find('='));
    auto const selector = name == "--database" || name == "--root" || value.starts_with("-C");
    auto const windowsName = value.substr(0, value.find(':'));
    auto const windowsSelector = app.get_allow_windows_style_options() &&
                                 (windowsName == "/database" || windowsName == "/root" || windowsName == "/C");

    // The path checks diagnose all leading dashes, including attached paths, with a './' hint.
    if (windowsSelector || (selector && option != "--root" && option != "--database"))
    {
      throwArgumentMismatch(CLI::ArgumentMismatch{option + " requires a value before the library selector; use " +
                                                  option + "=VALUE for literal text"});
    }
  }

  void bindBooleanFlagChecks(CLI::App& app,
                             std::vector<std::string> const& remaining,
                             std::span<std::string const> original)
  {
    // addBooleanFlag disables overrides. Fallthrough can expose the same option on several commands.
    auto const unboundFlag = [](CLI::Option const* option)
    { return option->get_disable_flag_override() && !option->get_trigger_on_parse(); };

    for (auto* const flag : app.get_options(unboundFlag))
    {
      AO_INVARIANT(
        flag->get_snames().empty(), "immediate spelling checks require long-only flags: {}", flag->get_name());
      flag->trigger_on_parse()->each(
        [flag, &remaining, original](std::string const&)
        {
          // CLI11 treats both an attached empty value and {} as the bare flag's default.
          if (auto const optValue = attachedOptionValue(remaining, original);
              optValue && (optValue->empty() || *optValue == "{}"))
          {
            throwArgumentMismatch(CLI::ArgumentMismatch::FlagOverride(flag->get_single_name()));
          }
        });
    }

    for (auto* const subcommand : app.get_subcommands({}))
    {
      bindBooleanFlagChecks(*subcommand, remaining, original);
    }
  }
} // namespace ao::cli
