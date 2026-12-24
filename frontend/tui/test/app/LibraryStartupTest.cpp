// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/app/LibraryStartup.h"

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/Error.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/library/LibrarySchemaPolicy.h>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <optional>

namespace ao::tui::test
{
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

  TEST_CASE("LibraryStartup - missing schema recovery only suggests CLI scan for the default database")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto const root = std::filesystem::path{"Music folder"};
    auto const database = root / ".aobus" / "library";
    auto const custom = std::filesystem::path{"custom"};

    auto const missingSchema = [&](auto const& path)
    {
      return libraryOpenDiagnostic(catalog,
                                   root,
                                   path,
                                   library::LibrarySchemaPolicy::RequireExisting,
                                   library::InitialLibraryCatalog::Empty,
                                   Error{.code = Error::Code::NotFound});
    };

    auto const recovery = missingSchema(database);
    CHECK(recovery.contains("\"Music folder\""));
    CHECK(recovery.contains("aobus -C . scan"));
    CHECK_FALSE(recovery.contains("aobus -C \""));
    CHECK(missingSchema(custom) ==
          i18n::requiredFormat(catalog, i18n::MessageId::TuiStartupMissingCustomSchema, {{"database", "\"custom\""}}));
  }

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
