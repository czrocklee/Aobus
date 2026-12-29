// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "cli/CliRuntime.h"
#include "cli/CommandRegistrations.h"
#include "cli/DryRunFlag.h"
#include "cli/Output.h"
#include <ao/library/LibraryInitialization.h>

#include <CLI/App.hpp>

#include <print>
#include <string_view>

namespace ao::cli
{
  struct InitReportDto final
  {
    std::string_view action = "init";
    bool dryRun = false;
    std::string_view status{};
  };

  namespace
  {
    void runInit(CliRuntime& cli, bool dryRun)
    {
      auto& io = cli.io();
      auto const report = [&](std::string_view status, std::string_view message)
      {
        if (io.format == OutputFormat::Plain)
        {
          std::println(io.out, "{}", message);
          return;
        }

        io.emitDocument(InitReportDto{.dryRun = dryRun, .status = status});
      };

      auto const mode = dryRun ? library::InitializationMode::Preview : library::InitializationMode::Apply;

      switch (cli.initializeLibrary(mode))
      {
        case library::InitializationStatus::WouldInitialize:
          report("would-initialize", "Would initialize library.");
          break;
        case library::InitializationStatus::Initialized: report("initialized", "Library initialized."); break;
        case library::InitializationStatus::AlreadyInitialized:
          report("already-initialized", "Library already initialized.");
          break;
      }
    }
  } // namespace

  void configureInitCommand(CLI::App& app, CliRuntime& cli)
  {
    auto* const cmd = app.add_subcommand("init", "Initialize an empty library without scanning music files");
    auto const* const dryRun = addDryRunFlag(*cmd);
    cmd->callback([&cli, dryRun] { runInit(cli, isDryRun(dryRun)); });
  }
} // namespace ao::cli
