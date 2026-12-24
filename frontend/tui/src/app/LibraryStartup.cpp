// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/app/LibraryStartup.h"

#include "tui/library/LibraryScanController.h"
#include "tui/preference/Preferences.h"
#include <ao/Error.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/library/LibrarySchemaPolicy.h>
#include <ao/rt/ConfigStore.h>
#include <ao/rt/library/LibraryPaths.h>
#include <ao/utility/Path.h>
#include <ao/utility/String.h>

#ifdef _WIN32
#include <ao/utility/FileAccessPath.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

#include <cstdint>
#include <cstdio>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <system_error>

namespace ao::tui
{
  namespace
  {
    Result<i18n::MessageCatalog> startupCatalog(std::optional<std::filesystem::path> const& optAppConfigPath)
    {
      if (optAppConfigPath)
      {
        auto store = rt::ConfigStore{*optAppConfigPath, rt::ConfigStore::OpenMode::ReadOnly};

        if (auto const prefsRes = loadPreferences(store); prefsRes && !prefsRes->language.empty())
        {
          return i18n::MessageCatalog::create(prefsRes->language);
        }
      }

      return i18n::MessageCatalog::createForSystemLocale();
    }

    enum class StartupAnswer : std::uint8_t
    {
      No,
      Yes,
      EndOfInput,
    };

    constexpr InitialScan initialScanFor(StartupAnswer answer) noexcept
    {
      return answer == StartupAnswer::Yes ? InitialScan::Start : InitialScan::Skip;
    }

    static_assert(initialScanFor(StartupAnswer::EndOfInput) == InitialScan::Skip);
    static_assert(initialScanFor(StartupAnswer::No) == InitialScan::Skip);
    static_assert(initialScanFor(StartupAnswer::Yes) == InitialScan::Start);

    Result<StartupAnswer> ask(i18n::MessageCatalog const& catalog, std::string_view question)
    {
      auto const unavailable = [&catalog]
      {
        return makeError(
          Error::Code::IoError, std::string{i18n::requiredText(catalog, i18n::MessageId::TuiStartupTerminalRequired)});
      };

#ifdef _WIN32
      DWORD mode = 0;

      if (!::GetConsoleMode(::GetStdHandle(STD_OUTPUT_HANDLE), &mode) ||
          !::GetConsoleMode(::GetStdHandle(STD_INPUT_HANDLE), &mode))
      {
        return unavailable();
      }

      auto* const input = stdin;
#else
      if (::isatty(STDOUT_FILENO) == 0)
      {
        return unavailable();
      }

      bool const redirected = ::isatty(STDIN_FILENO) == 0;
      auto const terminalPtr = std::unique_ptr<std::FILE, int (*)(std::FILE*)>{
        redirected ? std::fopen("/dev/tty", "r") : nullptr, &std::fclose};
      auto* const input = redirected ? terminalPtr.get() : stdin;

      if (input == nullptr)
      {
        return unavailable();
      }
#endif

      try
      {
        std::print("{} ", question);
      }
      catch (std::system_error const&)
      {
        return unavailable();
      }

      if (std::fflush(stdout) != 0)
      {
        return unavailable();
      }

      auto answer = std::string{};

      // libc++ filebuf can wait for a full buffer on /dev/tty even after Enter.
      for (auto ch = std::fgetc(input); ch != '\n'; ch = std::fgetc(input))
      {
        if (ch == EOF)
        {
          if (std::ferror(input) != 0)
          {
            return unavailable();
          }

          std::clearerr(input);
          return StartupAnswer::EndOfInput;
        }

        answer.push_back(static_cast<char>(ch));
      }

      return utility::isEqualIgnoringAsciiCase(answer, "y") || utility::isEqualIgnoringAsciiCase(answer, "yes")
               ? StartupAnswer::Yes
               : StartupAnswer::No;
    }
  } // namespace

  Result<std::optional<library::LibrarySchemaPolicy>> chooseLibrarySchemaPolicy(
    std::filesystem::path const& root,
    std::filesystem::path const& database,
    std::optional<std::filesystem::path> const& optAppConfigPath)
  {
    auto const markerRes = rt::inspectLibraryDatabase(database);

    if (!markerRes)
    {
      return std::unexpected{markerRes.error()};
    }

    if (*markerRes == rt::LibraryDatabaseMarker::Nonempty)
    {
      return library::LibrarySchemaPolicy::RequireExisting;
    }

    auto const catalogRes = startupCatalog(optAppConfigPath);

    if (!catalogRes)
    {
      return std::unexpected{catalogRes.error()};
    }

    auto const question = i18n::requiredFormat(*catalogRes,
                                               i18n::MessageId::TuiStartupCreateLibrary,
                                               {
                                                 {"root", std::format("{:?}", utility::pathToUtf8(root))},
                                                 {"database", std::format("{:?}", utility::pathToUtf8(database))},
                                               });
    auto const answerRes = ask(*catalogRes, question);

    if (!answerRes)
    {
      return std::unexpected{answerRes.error()};
    }

    if (*answerRes == StartupAnswer::EndOfInput)
    {
      return makeError(Error::Code::IoError,
                       std::string{i18n::requiredText(*catalogRes, i18n::MessageId::TuiStartupConfirmationIncomplete)});
    }

    if (*answerRes != StartupAnswer::Yes)
    {
      return std::nullopt;
    }

    return library::LibrarySchemaPolicy::InitializeIfEmpty;
  }

  Result<InitialScan> offerInitialScan(i18n::MessageCatalog const& catalog,
                                       library::InitialLibraryCatalog initialCatalog)
  {
    if (initialCatalog != library::InitialLibraryCatalog::Empty)
    {
      return InitialScan::Skip;
    }

    return ask(catalog, i18n::requiredText(catalog, i18n::MessageId::TuiStartupScanLibrary)).transform(initialScanFor);
  }

  void dispatchInitialScan(InitialScan const decision, LibraryScanController& controller)
  {
    if (decision == InitialScan::Start)
    {
      controller.start();
    }
  }

  std::string libraryOpenDiagnostic(i18n::MessageCatalog const& catalog,
                                    std::filesystem::path const& root,
                                    std::filesystem::path const& database,
                                    library::LibrarySchemaPolicy const policy,
                                    library::InitialLibraryCatalog const initialCatalog,
                                    Error const& error)
  {
    // A storage diagnostic can include native path bytes, not necessarily UTF-8.
    auto const detail = std::format("{:?}", error.message);
    auto const openFailed = [&detail] { return std::format("Failed to open library: {}", detail); };

    if (initialCatalog != library::InitialLibraryCatalog::Empty || error.code == Error::Code::Conflict ||
        error.code == Error::Code::ResourceBusy)
    {
      return openFailed();
    }

    auto const defaultDatabase = rt::LibraryPaths{root}.databasePath();
    auto const displayPath = std::format("{:?}", utility::pathToUtf8(database));
    auto ec = std::error_code{};
    bool const custom = database != defaultDatabase && !std::filesystem::equivalent(database, defaultDatabase, ec);

    if (policy == library::LibrarySchemaPolicy::InitializeIfEmpty)
    {
      return custom ? i18n::requiredFormat(catalog,
                                           i18n::MessageId::TuiStartupCustomCreationFailed,
                                           {{"database", displayPath}, {"detail", detail}})
                    : openFailed();
    }

    if (error.code != Error::Code::NotFound)
    {
      return openFailed();
    }

    if (custom)
    {
      return i18n::requiredFormat(catalog, i18n::MessageId::TuiStartupMissingCustomSchema, {{"database", displayPath}});
    }

#ifdef _WIN32
    auto const cliRootRes = utility::checkedFileSpelling(root);

    if (!cliRootRes || cliRootRes->native().starts_with(LR"(\\)") ||
        (*cliRootRes != root && !std::filesystem::equivalent(*cliRootRes, root, ec)))
    {
      return openFailed();
    }

    auto const& cliRoot = *cliRootRes;
#else
    auto const& cliRoot = root;
#endif
    return i18n::requiredFormat(catalog,
                                i18n::MessageId::TuiStartupMissingSchema,
                                {
                                  {"database", displayPath},
                                  {"root", std::format("{:?}", utility::pathToUtf8(cliRoot))},
                                  {"command", "aobus -C . scan"},
                                });
  }
} // namespace ao::tui
