// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "ImmediateOption.h"

#include <ao/Contract.h>

#include <CLI/App.hpp>
#include <CLI/Error.hpp>
#include <CLI/Option.hpp>
#include <CLI/Version.hpp>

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

  std::string_view recognizedOptionToken(std::vector<std::string> const& remaining,
                                         std::span<std::string const> original)
  {
    AO_INVARIANT(remaining.size() < original.size(), "recognized option must have an original argv slot");
    return original[remaining.size()];
  }

  [[noreturn]] void throwArgumentMismatch(CLI::ArgumentMismatch error)
  {
    AO_EXCEPTION_CARRIER(ForeignCallbackAdapter);
    throw error;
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
          auto const token = recognizedOptionToken(remaining, original);

          if (token.ends_with('=') || token.ends_with("={}") || token.ends_with(':') || token.ends_with(":{}"))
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
