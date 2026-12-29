// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/app/LibraryStartup.h"

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "testing/FilesystemTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/Error.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/library/LibrarySchemaPolicy.h>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <optional>
#include <string>

namespace ao::tui::test
{
  namespace
  {
    std::string missingSchemaDiagnostic(std::filesystem::path const& root, std::filesystem::path const& database)
    {
      return libraryOpenDiagnostic(ao::test::englishMessageCatalog(),
                                   root,
                                   database,
                                   library::LibrarySchemaPolicy::RequireExisting,
                                   library::InitialLibraryCatalog::Empty,
                                   Error{.code = Error::Code::NotFound, .message = "No existing library schema"});
    }
  } // namespace

  TEST_CASE("LibraryStartup - a nonempty custom database requires a schema even without a managed directory")
  {
    auto const temp = ao::test::TempDir{};
    auto const root = temp.path() / "Music";
    auto const database = temp.path() / "custom";
    REQUIRE(std::filesystem::create_directory(database));
    REQUIRE(std::ofstream{database / "data.mdb"}.put('x'));

    auto const policyRes = chooseLibrarySchemaPolicy(root, database, std::nullopt);
    REQUIRE(policyRes);
    CHECK(*policyRes == library::LibrarySchemaPolicy::RequireExisting);
    CHECK_FALSE(std::filesystem::exists(root));
  }

  TEST_CASE("LibraryStartup - missing schema recovery only suggests CLI init for the default database")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto const root = std::filesystem::path{"Music folder"};
    auto const database = root / ".aobus" / "library";
    auto const custom = std::filesystem::path{"custom"};

    auto const recovery = missingSchemaDiagnostic(root, database);
    CHECK(recovery.contains("\"Music folder\""));
    CHECK(recovery.contains("\naobus -C . init\n"));
    CHECK(recovery.contains("empty library"));
    CHECK_FALSE(recovery.contains("aobus -C . scan"));
    CHECK_FALSE(recovery.contains("aobus -C \""));
    CHECK(missingSchemaDiagnostic(root, custom) ==
          i18n::requiredFormat(catalog, i18n::TuiMessageId::StartupMissingCustomSchema, {{"database", "\"custom\""}}));
  }

  TEST_CASE("LibraryStartup - a directory alias of the default database offers CLI recovery")
  {
    auto const temp = ao::test::TempDir{};
    auto const database = temp.path() / ".aobus" / "library";
    auto const alias = temp.path() / "alias";
    REQUIRE(std::filesystem::create_directories(database));
#ifdef _WIN32
    auto const link = ao::test::JunctionFixture{database, alias};
#else
    auto const link = ao::test::SymlinkFixture{database, alias, ao::test::SymlinkType::Directory};
#endif
    REQUIRE(std::filesystem::equivalent(alias, database));
    CHECK(missingSchemaDiagnostic(temp.path(), alias).contains("aobus -C . init"));
  }

#ifdef _WIN32
  TEST_CASE("LibraryStartup - Windows CLI recovery uses an ordinary drive path for an extended music root")
  {
    auto const temp = ao::test::TempDir{};
    auto const root = (temp.path() / "Music folder").make_preferred();

    if (root.root_name().native().size() != 2)
    {
      SKIP("Extended drive paths require a temporary directory on a local drive");
    }

    auto const extended = std::filesystem::path{LR"(\\?\)" + root.native()};
    auto const unverified = missingSchemaDiagnostic(extended, extended / ".aobus" / "library");
    CHECK_FALSE(unverified.contains("aobus -C"));

    auto const database = root / ".aobus" / "library";
    REQUIRE(std::filesystem::create_directories(database));
    REQUIRE(std::filesystem::equivalent(extended, root));
    auto const recovery = missingSchemaDiagnostic(extended, database);
    CHECK(recovery.contains("aobus -C . init"));
    CHECK(recovery == missingSchemaDiagnostic(root, database));

    auto const device = std::filesystem::path{LR"(\\.\)" + root.native()};
    auto const failure = missingSchemaDiagnostic(device, device / ".aobus" / "library");
    CHECK(failure.contains("No existing library schema"));
    CHECK_FALSE(failure.contains("aobus -C"));
  }
#endif

  TEST_CASE("LibraryStartup - custom setup errors escape native bytes and do not suggest replacing a busy library")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto const describe = [&catalog](library::InitialLibraryCatalog initialCatalog, Error::Code code)
    {
      return libraryOpenDiagnostic(catalog,
                                   "music",
                                   "custom",
                                   library::LibrarySchemaPolicy::InitializeIfEmpty,
                                   initialCatalog,
                                   Error{.code = code, .message = "original failure: bad\xff\n\x1bname.mdb"});
    };
    auto const failed = describe(library::InitialLibraryCatalog::Empty, Error::Code::IoError);
    CHECK(failed.contains("\"custom\""));
    CHECK(failed.contains("original failure: bad"));
    CHECK(failed.contains("name.mdb"));
    CHECK_FALSE(failed.contains('\xff'));
    CHECK_FALSE(failed.contains('\n'));
    CHECK_FALSE(failed.contains('\x1b'));
    CHECK(failed.contains("--database"));
    CHECK_FALSE(failed.contains("aobus -C"));
    auto const conflict = describe(library::InitialLibraryCatalog::Empty, Error::Code::Conflict);
    CHECK(conflict.contains("original failure"));
    CHECK_FALSE(conflict.contains('\xff'));
    CHECK_FALSE(conflict.contains("--database"));
    CHECK_FALSE(describe(library::InitialLibraryCatalog::Empty, Error::Code::ResourceBusy).contains("--database"));
    CHECK_FALSE(describe(library::InitialLibraryCatalog::Unchecked, Error::Code::IoError).contains("--database"));
    CHECK_FALSE(describe(library::InitialLibraryCatalog::Nonempty, Error::Code::CorruptData).contains("--database"));
  }
} // namespace ao::tui::test
