// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/app/App.h"
#include "tui/image/CoverArt.h"
#include <ao/AppVersion.h>
#include <ao/Contract.h>
#include <ao/rt/Log.h>
#include <ao/rt/library/LibraryPaths.h>
#include <ao/utility/UnicodeText.h>

#include <CLI/CLI.hpp>

#if defined(_MSC_VER) && defined(AOBUS_USE_MIMALLOC)
// Linking mimalloc alone does not replace MSVC's global C++ allocation
// operators. Define the forwarding operators in an executable TU so /OPT:REF
// cannot discard the mimalloc reference.
#include <mimalloc-new-delete.h> // NOLINT(misc-include-cleaner) -- installs global allocation operators
#endif

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <initializer_list>
#include <map>
#include <print>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace
{
  void resolvePaths(ao::tui::AppOptions& options)
  {
    options.libraryRoot = std::filesystem::absolute(options.libraryRoot).lexically_normal();
    auto const libraryPaths = ao::rt::LibraryPaths{options.libraryRoot};
    options.databasePath = options.databasePath.empty()
                             ? libraryPaths.databasePath()
                             : std::filesystem::absolute(options.databasePath).lexically_normal();
    options.configPath = options.configPath.empty() ? libraryPaths.managedDataPath() / "tui-workspace.yaml"
                                                    : std::filesystem::absolute(options.configPath).lexically_normal();

    if (auto const rootRes = ao::rt::validateLibraryDirectory(options.libraryRoot); !rootRes)
    {
      std::println(stderr, "--library: {}", rootRes.error().message);
      std::exit(1);
    }

    if (auto const parentRes = ao::rt::validateLibraryDirectory(options.configPath.parent_path()); !parentRes)
    {
      std::println(stderr, "--config: {}", parentRes.error().message);
      std::exit(1);
    }
  }

  bool isStartupOption(CLI::App const& app, std::string const& value)
  {
    if (value.starts_with('-'))
    {
      auto const length = value.starts_with("--") ? value.find('=') : 2U;
      return app.get_option_no_throw(value.substr(0, length)) != nullptr;
    }

    if (app.get_allow_windows_style_options() && value.starts_with('/'))
    {
      auto const name = value.substr(0, value.find(':')).substr(1);
      return app.get_option_no_throw("--" + name) != nullptr ||
             (name.size() == 1 && app.get_option_no_throw("-" + name) != nullptr);
    }

    return false;
  }

  void checkRequiredValue(CLI::App const& app, std::string const& option, std::string const& value)
  {
    if (isStartupOption(app, value))
    {
      std::exit(app.exit(CLI::ArgumentMismatch{option + " requires a value before the next option; use " + option +
                                               "=VALUE to disambiguate"}));
    }
  }

  ao::tui::AppOptions parseOptions(std::span<char*> args)
  {
    auto options = ao::tui::AppOptions{};
    auto app = CLI::App{"Aobus terminal player. Creating a library requires interactive confirmation, even with an "
                        "explicit --library or --database path."};
    auto systemMedia = std::string{"auto"};

    app.strict_attached_values();
    app.required_value_callback(checkRequiredValue);
    auto const* library =
      app
        .add_option("-l,--library",
                    options.libraryRoot,
                    "Music folder (default: working directory; empty paths are invalid; ignores AOBUS_ROOT)")
        ->disable_vector_escape();
    auto const* database =
      app.add_option("--database", options.databasePath, "Aobus library database path")->disable_vector_escape();
    auto const* config =
      app.add_option("--config", options.configPath, "TUI workspace config path")->disable_vector_escape();
    app
      .add_option(
        "--cover-art-mode",
        options.coverArtMode,
        "Cover art renderer (default: saved preference, otherwise auto; monochrome when NO_COLOR is nonempty)")
      ->check(CLI::IsMember{ao::tui::kCoverArtModes | std::views::transform(&ao::tui::CoverArtModeDescriptor::name) |
                            std::ranges::to<std::vector<std::string_view>>()});
    app.add_option("--system-media", systemMedia, "System media controls (auto or off)")
      ->check(CLI::IsMember{{"auto", "off"}})
      ->capture_default_str();
    app.add_flag_callback(
      "--version",
      []
      {
        std::println("Aobus TUI {}", ao::kAppVersion);
        std::exit(0);
      },
      "Show version information");

    auto const logMapping = std::map<std::string, ao::rt::LogLevel>{
      {"trace", ao::rt::LogLevel::Trace},
      {"debug", ao::rt::LogLevel::Debug},
      {"info", ao::rt::LogLevel::Info},
      {"warn", ao::rt::LogLevel::Warn},
      {"error", ao::rt::LogLevel::Error},
      {"critical", ao::rt::LogLevel::Critical},
      {"off", ao::rt::LogLevel::Off},
    };

    app.add_option("--log-level", options.logLevel, "Set the logging level")
      ->transform(CLI::CheckedTransformer{logMapping, CLI::ignore_case});

    try
    {
      app.parse(static_cast<std::int32_t>(args.size()), args.data());

      for (auto const* option : {library, database, config})
      {
        if (option->count() != 0 && option->results().front().empty())
        {
          std::println(stderr, "{} requires a nonempty path", option->get_name());
          std::exit(1);
        }
      }

      resolvePaths(options);
    }
    catch (CLI::ParseError const& e)
    {
      std::exit(app.exit(e));
    }
    catch (std::filesystem::filesystem_error const& error)
    {
      std::println(stderr, "TUI path error: {}", ao::utility::quoteDiagnosticText(error.what()));
      std::exit(1);
    }

    options.systemMediaEnabled = systemMedia == "auto";
    return options;
  }
} // namespace

int main(int argc, char* argv[])
{
  try
  {
    return ao::tui::run(parseOptions({argv, static_cast<std::size_t>(argc)}));
  }
  catch (...)
  {
    AO_FATAL_EXCEPTION(std::current_exception(), "TUI process root");
  }
}
