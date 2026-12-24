// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/rt/library/LibraryPaths.h>

#include "library/testing/MusicLibraryTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "testing/FilesystemTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/Error.h>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <ios>
#include <string>

namespace ao::rt::test
{
  TEST_CASE("LibraryPaths - derives the canonical paths for a music root")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const paths = LibraryPaths{tempDir.path()};

    CHECK(paths.managedDataPath() == tempDir.path() / ".aobus");
    CHECK(paths.databasePath() == tempDir.path() / ".aobus" / "library");
    CHECK(paths.logsPath() == tempDir.path() / ".aobus" / "logs");
  }

  TEST_CASE("LibraryPaths - detects a database created by MusicLibrary")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const paths = LibraryPaths{tempDir.path()};

    CHECK_FALSE(paths.hasExistingDatabase());
    CHECK(ao::test::requireValue(inspectLibraryDatabase(paths.databasePath())) ==
          LibraryDatabaseMarker::MissingOrEmpty);
    CHECK_FALSE(std::filesystem::exists(paths.managedDataPath()));

    std::filesystem::create_directories(paths.databasePath());
    CHECK_FALSE(paths.hasExistingDatabase());
    CHECK(ao::test::requireValue(inspectLibraryDatabase(paths.databasePath())) ==
          LibraryDatabaseMarker::MissingOrEmpty);
    CHECK(std::filesystem::is_empty(paths.databasePath()));

    {
      auto const library = library::test::makeTestMusicLibrary(tempDir.path(), paths.databasePath());
      CHECK(library.databasePath() == paths.databasePath());
      CHECK(paths.hasExistingDatabase());
    }

    CHECK(paths.hasExistingDatabase());
  }

  TEST_CASE("LibraryPaths - an empty data file is not an existing database")
  {
    // The Windows data-file preparation creates the file before LMDB initializes
    // it, so a preparation or open that fails afterwards leaves an empty one. Read
    // as an existing library it would skip the first scan and leave the library
    // permanently empty, so only a file with content counts.
    auto const tempDir = ao::test::TempDir{};
    auto const paths = LibraryPaths{tempDir.path()};
    std::filesystem::create_directories(paths.databasePath());

    auto const dataPath = paths.databasePath() / "data.mdb";
    {
      std::ofstream{dataPath, std::ios::binary};
    }

    REQUIRE(std::filesystem::exists(dataPath));
    auto const lockPath = paths.databasePath() / "lock.mdb";
    REQUIRE(std::ofstream{lockPath}.put('x'));
    CHECK_FALSE(paths.hasExistingDatabase());
    CHECK(ao::test::requireValue(inspectLibraryDatabase(paths.databasePath())) ==
          LibraryDatabaseMarker::MissingOrEmpty);
    CHECK(std::filesystem::file_size(dataPath) == 0);
    CHECK(std::filesystem::file_size(lockPath) == 1);
  }

  TEST_CASE("LibraryPaths - any nonempty data file is a marker, even through a valid link")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const paths = LibraryPaths{tempDir.path()};
    REQUIRE(std::filesystem::create_directories(paths.databasePath()));
    auto const target = tempDir.path() / "unvalidated";
    REQUIRE(std::ofstream{target}.put('x'));
    auto const link = ao::test::SymlinkFixture{target, paths.databasePath() / "data.mdb", ao::test::SymlinkType::File};
    CHECK(ao::test::requireValue(inspectLibraryDatabase(paths.databasePath())) == LibraryDatabaseMarker::Nonempty);
    CHECK(paths.hasExistingDatabase());
    CHECK(std::filesystem::file_size(target) == 1);
  }

  TEST_CASE("LibraryPaths - inspection follows directory links and rejects dangling targets")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const target = tempDir.path() / "target";
    auto const alias = tempDir.path() / "alias";
    REQUIRE(std::filesystem::create_directory(target));
#ifdef _WIN32
    auto const link = ao::test::JunctionFixture{target, alias};
#else
    auto const link = ao::test::SymlinkFixture{target, alias, ao::test::SymlinkType::Directory};
#endif
    CHECK(ao::test::requireValue(inspectLibraryDatabase(alias)) == LibraryDatabaseMarker::MissingOrEmpty);
    REQUIRE(std::ofstream{target / "data.mdb"}.put('x'));
    CHECK(ao::test::requireValue(inspectLibraryDatabase(alias)) == LibraryDatabaseMarker::Nonempty);
    REQUIRE(std::filesystem::remove(target / "data.mdb"));
    REQUIRE(std::filesystem::remove(target));
    auto const markerRes = inspectLibraryDatabase(alias);
    REQUIRE_FALSE(markerRes);
    CHECK(markerRes.error().code == Error::Code::IoError);
    CHECK_FALSE(inspectLibraryDatabase(alias / "child"));
  }

#ifndef _WIN32
  TEST_CASE("LibraryPaths - inspection errors escape control characters in paths")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const databasePath = tempDir.path() / "bad\npath\x1b";
    REQUIRE(std::ofstream{databasePath});
    auto const markerRes = inspectLibraryDatabase(databasePath);
    REQUIRE_FALSE(markerRes);
    CHECK(markerRes.error().message.contains("bad\\npath"));
    CHECK_FALSE(markerRes.error().message.contains('\n'));
    CHECK_FALSE(markerRes.error().message.contains('\x1b'));
  }
#endif

  TEST_CASE("LibraryPaths - inspection rejects invalid paths rather than reporting missing data")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const databasePath = tempDir.path() / "custom";
    auto const dataPath = databasePath / "data.mdb";
    auto const checkError = [&]
    {
      auto const markerRes = inspectLibraryDatabase(databasePath);
      REQUIRE_FALSE(markerRes);
      CHECK(markerRes.error().code == Error::Code::IoError);
    };

    SECTION("file in place of the directory")
    {
      REQUIRE(std::ofstream{databasePath});
      checkError();
    }

    SECTION("directory in place of the file")
    {
      REQUIRE(std::filesystem::create_directories(dataPath));
      checkError();
    }

    SECTION("dangling data file")
    {
      REQUIRE(std::filesystem::create_directory(databasePath));
      auto const link = ao::test::SymlinkFixture{tempDir.path() / "missing", dataPath, ao::test::SymlinkType::File};
      checkError();
    }

    SECTION("inaccessible database directory")
    {
      REQUIRE(std::filesystem::create_directory(databasePath));
      REQUIRE(std::ofstream{dataPath}.put('x'));
      auto const access = ao::test::ScopedDirectoryAccessGuard{databasePath, ao::test::DeniedDirectoryAccess::Read};

      if (!access.isEffective())
      {
        SKIP("The current process can bypass directory access restrictions");
      }

      checkError();
    }
  }
} // namespace ao::rt::test
