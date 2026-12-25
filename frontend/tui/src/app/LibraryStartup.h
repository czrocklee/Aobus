// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/Error.h>
#include <ao/library/LibrarySchemaPolicy.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace ao::i18n
{
  class MessageCatalog;
}

namespace ao::tui
{
  class LibraryScanController;

  enum class InitialScan : std::uint8_t
  {
    Skip,
    Start,
  };

  /// An empty choice means the user declined creation. No destination may be prepared before this returns a policy.
  Result<std::optional<library::LibrarySchemaPolicy>> chooseLibrarySchemaPolicy(
    std::filesystem::path const& root,
    std::filesystem::path const& database,
    std::optional<std::filesystem::path> const& optAppConfigPath);

  Result<InitialScan> offerInitialScan(i18n::MessageCatalog const& catalog,
                                       library::InitialLibraryCatalog initialCatalog);
  void dispatchInitialScan(InitialScan decision, LibraryScanController& controller);

  std::string libraryOpenDiagnostic(i18n::MessageCatalog const& catalog,
                                    std::filesystem::path const& root,
                                    std::filesystem::path const& database,
                                    library::LibrarySchemaPolicy policy,
                                    library::InitialLibraryCatalog initialCatalog,
                                    Error const& error);
} // namespace ao::tui
