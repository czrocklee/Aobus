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

  TEST_CASE("LibraryPaths - an embedded NUL cannot turn a nonempty file into a database marker")
  {
    auto const tempDir = ao::test::TempDir{};
    auto path = tempDir.path() / "file";
    REQUIRE(std::ofstream{path}.put('x'));
    path += std::filesystem::path::value_type{};
    path += "suffix";

    CHECK_FALSE(LibraryPaths{path}.hasExistingDatabase());
    auto const markerRes = inspectLibraryDatabase(path);
    REQUIRE_FALSE(markerRes);
    CHECK(markerRes.error().code == Error::Code::InvalidInput);
  }

#ifdef _WIN32
  TEST_CASE("LibraryPaths - Windows rejects an unpaired UTF-16 surrogate in a database path")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const markerRes = inspectLibraryDatabase(tempDir.path() / std::wstring(1, static_cast<wchar_t>(0xD800)));
    CHECK(std::filesystem::is_empty(tempDir.path()));
    REQUIRE_FALSE(markerRes);
    CHECK(markerRes.error().code == Error::Code::InvalidInput);
  }

  TEST_CASE("LibraryPaths - Windows distinguishes invalid directory names from missing paths")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const missing = tempDir.path() / "new";
    auto const invalid = tempDir.path() / "bad|name";
    CHECK(validateLibraryDirectory(missing));
    CHECK(ao::test::requireValue(inspectLibraryDatabase(missing)) == LibraryDatabaseMarker::MissingOrEmpty);

    auto const directoryRes = validateLibraryDirectory(invalid);
    REQUIRE_FALSE(directoryRes);
    CHECK(directoryRes.error().code == Error::Code::IoError);
    auto const markerRes = inspectLibraryDatabase(invalid);
    REQUIRE_FALSE(markerRes);
    CHECK(markerRes.error().code == Error::Code::IoError);
    CHECK(std::filesystem::is_empty(tempDir.path()));
  }

  TEST_CASE("LibraryPaths - ordinary and extended Windows paths inspect the same database")
  {
    auto const tempDir = ao::test::TempDir{};

    if (tempDir.path().root_name().native().size() != 2)
    {
      SKIP("Extended drive paths require a temporary directory on a local drive");
    }

    auto const databasePath = (tempDir.path() / "db").make_preferred();
    auto const extendedPath = std::filesystem::path{LR"(\\?\)" + databasePath.native()};
    auto const checkMarker = [&](LibraryDatabaseMarker expected)
    {
      CHECK(ao::test::requireValue(inspectLibraryDatabase(databasePath)) == expected);
      CHECK(ao::test::requireValue(inspectLibraryDatabase(extendedPath)) == expected);
    };

    SECTION("missing directory directly under the drive root")
    {
      auto const missing =
        (tempDir.path().root_path() / (tempDir.path().filename().native() + L"_missing")).make_preferred();
      auto const extended = std::filesystem::path{LR"(\\?\)" + missing.native()};

      for (auto const& path : {missing, extended})
      {
        REQUIRE(std::filesystem::symlink_status(path).type() == std::filesystem::file_type::not_found);
        CHECK(ao::test::requireValue(inspectLibraryDatabase(path)) == LibraryDatabaseMarker::MissingOrEmpty);
        CHECK(std::filesystem::symlink_status(path).type() == std::filesystem::file_type::not_found);
      }
    }

    SECTION("missing, empty and nonempty data file")
    {
      checkMarker(LibraryDatabaseMarker::MissingOrEmpty);
      REQUIRE(std::filesystem::create_directory(databasePath));
      REQUIRE(std::filesystem::equivalent(databasePath, extendedPath));
      auto const dataPath = databasePath / "data.mdb";
      REQUIRE(std::ofstream{dataPath});
      checkMarker(LibraryDatabaseMarker::MissingOrEmpty);
      REQUIRE(std::ofstream{dataPath}.put('x'));
      checkMarker(LibraryDatabaseMarker::Nonempty);
    }

    SECTION("dangling junction ancestor")
    {
      auto const target = tempDir.path() / "target";
      REQUIRE(std::filesystem::create_directory(target));
      auto const link = ao::test::JunctionFixture{target, databasePath};
      checkMarker(LibraryDatabaseMarker::MissingOrEmpty);
      REQUIRE(std::filesystem::remove(target));
      auto const markerRes = inspectLibraryDatabase(extendedPath / "child");
      REQUIRE_FALSE(markerRes);
      CHECK(markerRes.error().code == Error::Code::IoError);
    }
  }
#else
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

#ifndef _WIN32
    SECTION("unreadable empty data file in an accessible directory")
    {
      REQUIRE(std::filesystem::create_directory(databasePath));
      REQUIRE(std::ofstream{dataPath});
      auto const restore = ao::test::denyFileAccess(dataPath);
      REQUIRE(std::filesystem::file_size(dataPath) == 0);
      checkError();
    }
#endif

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
