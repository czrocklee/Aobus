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
#include <ao/Error.h>
#include <ao/utility/FilesystemInspection.h>

#include <CLI/CLI.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <map>
#include <optional>
#include <ostream>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <utility>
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

    [[noreturn]] void rejectOptionAsPath(std::string_view option, std::filesystem::path const& path)
    {
      throwCommandError(Error::Code::InvalidInput,
                        "{} received {} as its path; supply the missing path or prefix a literal name with './'",
                        option,
                        utility::quoteDiagnosticPath(path));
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

    std::int32_t runCommand(std::int32_t argc, char const* const* argv, CliRuntime& cli)
    {
      auto& io = cli.io();
      // CLI11 parses args in place. Both vectors outlive the command tree: raw
      // operands come from args, attached text from the immutable original copy.
      auto args = std::vector<std::string>{};
      auto originalArgs = std::vector<std::string>{};
      auto optSelectorBoundary = std::optional<std::size_t>{};
      bool rootMarker = false;
      auto app = CLI::App{"Aobus CLI - aobus\nIn scripts, put --root and --database before the command."};
      app.require_subcommand(1);
      app.fallthrough();
      app.strict_attached_values();
      app.required_value_callback(checkRequiredValue);
      app.command_marker_callback(
        [&app, &optSelectorBoundary, &rootMarker](CLI::App const& command)
        {
          if (&command == &app)
          {
            rootMarker = true;
          }
          else if (!optSelectorBoundary)
          {
            optSelectorBoundary = app.parse_order().size();
          }
        });
      auto const* const root =
        app.add_option("-C,--root", cli.options().root, "music root")->envname("AOBUS_ROOT")->disable_vector_escape();
      // Binding the optional directly would turn an explicit empty argument into a default database selection.
      auto const* const database = app
                                     .add_option_function<std::filesystem::path>(
                                       "--database",
                                       [&cli](auto const& path) { cli.options().optDatabasePath = path; },
                                       "database directory (default: <root>/.aobus/library; "
                                       "relative paths use the working directory)")
                                     ->disable_vector_escape();
      auto const outputMapping = std::map<std::string, OutputFormat>{
        {"plain", OutputFormat::Plain},
        {"yaml", OutputFormat::Yaml},
        {"json", OutputFormat::Json},
      };
      app.add_option("-O,--output", io.format, "output format (plain, yaml, json)")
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
        app.parse_complete_callback(
          [&app, &cli, root, database, &optSelectorBoundary, &rootMarker]
          {
            // CLI11 can enter a command after a root '--' without recording it for help or command validation.
            if (rootMarker)
            {
              throwArgumentMismatch(CLI::ArgumentMismatch{"Specify exactly one command before '--'"});
            }

            validateCommandPath(app);

            if (optSelectorBoundary)
            {
              for (auto const* option : std::span{app.parse_order()}.subspan(*optSelectorBoundary))
              {
                if (option == root || option == database)
                {
                  throwArgumentMismatch(CLI::ArgumentMismatch{"Specify " + option->get_name() + " before '--'"});
                }
              }
            }

            auto const& options = cli.options();

            if (options.optDatabasePath && options.optDatabasePath->empty())
            {
              throwCommandError(Error::Code::InvalidInput, "the database path must not be empty");
            }

            if (options.optDatabasePath && options.optDatabasePath->native().starts_with('-'))
            {
              rejectOptionAsPath("--database", *options.optDatabasePath);
            }

            // Only an explicit -C can consume the next argument. AOBUS_ROOT cannot.
            if (options.root.native().starts_with('-') && std::ranges::contains(app.parse_order(), root))
            {
              rejectOptionAsPath("--root", options.root);
            }
          });

        app.parse(args);
      }
      catch (CLI::CallForAllHelp const&)
      {
        writeHelpTree(app, app.get_name(), io.out);
      }
      catch (CLI::ParseError const& e)
      {
        return app.exit(e, io.out, io.err);
      }

      return 0;
    }
  } // namespace

  std::int32_t run(std::int32_t argc,
                   char const* const* argv,
                   std::ostream& out,
                   std::ostream& err,
                   CliRunOptions const options)
  {
    auto optRevision = std::optional<std::uint64_t>{};
    auto optError = std::optional<std::string>{};
    auto optOutputError = std::optional<std::string>{};

    // A live session must report its revision under the writer lease and release it before a blocking flush.
    {
      auto cli = CliRuntime{
        out, err, options.musicLibraryPinnedMapBytes, options.musicLibraryDurability, options.optCacheDirectory};

      try
      {
        if (auto const status = runCommand(argc, argv, cli); status != 0)
        {
          return status;
        }
      }
      catch (CommandError const& e)
      {
        optError = e.what();
      }
      catch (...)
      {
        AO_FATAL_EXCEPTION(std::current_exception(), "CLI process root");
      }

      optRevision = cli.committedRevision();
      optOutputError = std::move(cli.io().optEncodingError);
    }

    out.flush();

    if (optError)
    {
      std::println(err, "{}", *optError);
    }

    if (!out)
    {
      if (optOutputError)
      {
        std::println(err, "{}", *optOutputError);
      }

      optOutputError = "failed to write stdout";
    }

    if (!optOutputError)
    {
      return optError ? 1 : 0;
    }

    if (optRevision)
    {
      std::println(err,
                   "{}; library changes committed through revision {}. Check the library before retrying.",
                   *optOutputError,
                   *optRevision);
      return 2;
    }

    std::println(err, "{}", *optOutputError);
    return 1;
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
