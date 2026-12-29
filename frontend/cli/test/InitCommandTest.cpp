// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "cli/test/CliTestSupport.h"
#include "testing/FilesystemTestSupport.h"
#include <ao/rt/library/LibraryPaths.h>
#include <ao/yaml/RymlAdapter.h>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <string_view>

namespace ao::cli::test
{
  namespace fs = std::filesystem;

  TEST_CASE("CLI - init creates an empty library without scanning or resetting existing tracks")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "one.flac");
    fixture.copyAudio("hires.flac", "two.flac");

    auto const preview = fixture.run({"init", "--dry-run"});
    REQUIRE(preview.status == 0);
    CHECK(preview.out == "Would initialize library.\n");
    CHECK(preview.err.empty());
    CHECK_FALSE(fs::exists(rt::LibraryPaths{fixture.root()}.managedDataPath()));

    auto const created = fixture.run({"init"});
    REQUIRE(created.status == 0);
    CHECK(created.out == "Library initialized.\n");
    CHECK(created.err.empty());
    auto const empty = fixture.run({"track", "show"});
    REQUIRE(empty.status == 0);
    CHECK(empty.out.empty());

    REQUIRE(fixture.run({"track", "create", "one.flac"}).status == 0);
    auto const before = fixture.run({"lib", "show"});
    REQUIRE(before.status == 0);
    auto const repeated = fixture.run({"init"});
    REQUIRE(repeated.status == 0);
    CHECK(repeated.out == "Library already initialized.\n");
    auto const after = fixture.run({"lib", "show"});
    REQUIRE(after.status == 0);
    CHECK(after.out == before.out);
    auto const tracks = fixture.run({"track", "show"});
    REQUIRE(tracks.status == 0);
    CHECK(contains(tracks.out, "Test Title"));
    CHECK_FALSE(contains(tracks.out, "HiRes Title"));
    auto const scan = fixture.run({"scan", "--dry-run"});
    REQUIRE(scan.status == 0);
    CHECK(contains(scan.out, "new two.flac"));
  }

  TEST_CASE("CLI - init works without permission to list the music folder")
  {
    auto const fixture = CliFixture{};
    REQUIRE(fs::create_directories(rt::LibraryPaths{fixture.root()}.databasePath()));
    auto const access = ao::test::ScopedDirectoryAccessGuard{fixture.root(), ao::test::DeniedDirectoryAccess::List};

    if (!access.isEffective())
    {
      SKIP("The current process can bypass directory access restrictions");
    }

    REQUIRE(fixture.run({"init", "--dry-run"}).status == 0);
    fixture.initialize();
    checkDomainFailure(fixture.run({"scan", "--dry-run"}), "scan failed:");
  }

  TEST_CASE("CLI - init YAML receipts distinguish preview and creation from an existing library")
  {
    auto const fixture = CliFixture{};
    auto const check = [&](bool dryRun, std::string_view status)
    {
      auto const result = dryRun ? fixture.run({"-Oyaml", "init", "--dry-run"}) : fixture.run({"-Oyaml", "init"});
      REQUIRE(result.status == 0);
      CHECK(result.err.empty());
      auto const report = parseYaml(result.out);
      auto const root = report.rootref();
      REQUIRE(root.num_children() == 3);
      CHECK(yaml::scalarView(root["action"]) == "init");
      CHECK_FALSE(root["dryRun"].is_val_quoted());
      CHECK(yaml::scalarView(root["dryRun"]) == (dryRun ? "true" : "false"));
      CHECK(yaml::scalarView(root["status"]) == status);
    };

    check(true, "would-initialize");
    CHECK(fs::is_empty(fixture.root()));
    check(false, "initialized");
    check(true, "already-initialized");
    check(false, "already-initialized");
  }

  TEST_CASE("CLI - invalid storage never prompts the user to create a library")
  {
    auto const fixture = CliFixture{};
    auto const database = rt::LibraryPaths{fixture.root()}.databasePath();
    REQUIRE(fs::create_directories(database));
    auto const data = database / "data.mdb";
    REQUIRE(std::ofstream{data}.put('x'));

    auto const checkFailure = [](CliResult const& result, std::string_view prefix)
    {
      checkDomainFailure(result, prefix);
      CHECK_FALSE(contains(result.err, "aobus -C . init"));
      CHECK_FALSE(contains(result.err, "no existing library"));
    };

    checkFailure(fixture.run({"init", "--dry-run"}), "failed to initialize library:");
    checkFailure(fixture.run({"init"}), "failed to initialize library:");
    checkFailure(fixture.run({"lib", "show"}), "failed to open library:");
    CHECK(fs::file_size(data) == 1);
  }
} // namespace ao::cli::test
