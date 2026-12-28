// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "cli/Run.h"

#include "cli/CliRuntime.h"
#include "cli/CommandError.h"
#include "cli/CommandRegistrations.h"
#include "cli/ImmediateOption.h"
#include "cli/Output.h"
#include <ao/AppVersion.h>
#include <ao/Contract.h>

#include <CLI/CLI.hpp>

#include <cstdint>
#include <exception>
#include <map>
#include <ostream>
#include <print>
#include <string>
#include <vector>

namespace ao::cli
{
  namespace
  {
    void validateCommandPath(CLI::App const& app)
    {
      auto selected = app.get_subcommands();

      while (!selected.empty())
      {
        if (selected.size() != 1)
        {
          throwArgumentMismatch(CLI::ArgumentMismatch{"Specify exactly one command"});
        }

        auto const& command = *selected.front();

        // CLI11 2.7.2 can select a child via a dotted option without parsing its name.
        // https://github.com/CLIUtils/CLI11/issues/1529
        if (!command.parsed())
        {
          auto path = command.get_name();

          for (auto const* parent = command.get_parent(); parent != &app; parent = parent->get_parent())
          {
            path.insert(0, parent->get_name() + ' ');
          }

          throwArgumentMismatch(CLI::ArgumentMismatch{"Specify the command explicitly: " + path});
        }

        selected = command.get_subcommands();
      }
    }

    void writeHelpTree(CLI::App const& app, std::string const& commandPath, std::ostream& out)
    {
      out << app.get_formatter()->make_help(&app, commandPath, CLI::AppFormatMode::Normal);

      for (auto const* const subcommand :
           app.get_subcommands([](CLI::App const* sub) { return !sub->get_name().empty(); }))
      {
        out << "\n\n";
        writeHelpTree(*subcommand, commandPath + " " + subcommand->get_name(), out);
      }
    }
  } // namespace

  std::int32_t run(std::int32_t argc,
                   char const* const* argv,
                   std::ostream& out,
                   std::ostream& err,
                   CliRunOptions const options)
  {
    auto cli = CliRuntime{
      out, err, options.musicLibraryPinnedMapBytes, options.musicLibraryDurability, options.optCacheDirectory};
    // CLI11 parses args in place. Both vectors outlive the command tree: raw
    // operands come from args, attached text from the immutable original copy.
    auto args = std::vector<std::string>{};
    auto originalArgs = std::vector<std::string>{};
    auto app = CLI::App{"Aobus CLI - aobus"};
    app.require_subcommand(1);
    app.fallthrough();
    app.strict_attached_values();
    app.add_option("-C,--root", cli.options().root, "music root")->envname("AOBUS_ROOT");
    auto const outputMapping = std::map<std::string, OutputFormat>{
      {"plain", OutputFormat::Plain},
      {"yaml", OutputFormat::Yaml},
      {"json", OutputFormat::Json},
    };
    app.add_option("-O,--output", cli.options().format, "output format (plain, yaml, json)")
      ->transform(CLI::CheckedTransformer{outputMapping, CLI::ignore_case});
    app.set_help_all_flag("--help-all", "Print this help message and all subcommand help");
    app.set_version_flag("--version", kAppVersion);

    try
    {
      app.name(argv[0]);

      for (std::int32_t index = argc - 1; index > 0; --index)
      {
        args.emplace_back(argv[index]);
      }

      originalArgs = args;
      configureTrackCommand(app, cli, args, originalArgs);
      configureListCommand(app, cli);
      configureInitCommand(app, cli);
      configureScanCommand(app, cli);
      configureTagCommand(app, cli);
      configureLibCommand(app, cli);
      bindBooleanFlagChecks(app, args, originalArgs);
      app.parse_complete_callback([&app] { validateCommandPath(app); });

      app.parse(args);
      return 0;
    }
    catch (CLI::CallForAllHelp const&)
    {
      writeHelpTree(app, "aobus", out);
      return 0;
    }
    catch (CLI::ParseError const& e)
    {
      return app.exit(e, out, err);
    }
    catch (CommandError const& e)
    {
      // Flush any buffered stdout summary before the stderr diagnostic so a
      // merged stream keeps the summary ahead of the error.
      out.flush();
      std::println(err, "{}", e.what());
      return 1;
    }
    catch (...)
    {
      AO_FATAL_EXCEPTION(std::current_exception(), "CLI process root");
    }
  }

  std::int32_t run(std::vector<std::string> const& args,
                   std::ostream& out,
                   std::ostream& err,
                   CliRunOptions const options)
  {
    auto argv = std::vector<char const*>{};
    argv.reserve(args.size());

    for (auto const& argument : args)
    {
      argv.push_back(argument.c_str());
    }

    return run(static_cast<std::int32_t>(argv.size()), argv.data(), out, err, options);
  }
} // namespace ao::cli
